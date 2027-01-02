# M975 - Render Settings Camera Re-Render

A scene topology change can leave USDRender stuck on an error that is no longer true. Repro from the user (2026-12-30): USDSphere → USDRenderSettings → USDRender fails, correctly, with "The render settings prim at … names no camera to render through." Adding a camera upstream leaves that error in place, and so does deleting the camera and attaching another. Found first in M628 - Texture Budget For Small Devices (`Tests/gui/m628_textured_viewer.py`), with USDCard + USDCamera + USDLight → USDMerge → USDRenderSettings → USDRender → Viewer.

Root cause, from the 2026-12-30 investigation against `origin/main` (line numbers approximate):
- `USDRenderSettings::onInputChanged` and `onNodeHashChanged` (`Engine/Nodes/Scene/USDRenderSettings.cpp` ~427-439) queue `refreshCameraMenu` (~454), which walks the stage on a `SceneWorker` through `SceneMenuRefresh::start` (`Engine/Nodes/Scene/SceneNodeAuthoring.cpp` ~1235). `applyCameraMenu` (~487-522) then runs on the main thread.
- So the menu settles after the render that the topology change already triggered. That render sees an empty menu and fails, and USDRender sets its persistent error (`Engine/Nodes/Scene/USDRender.cpp` ~3121, ~3274).
- `populateChoices` changes the effective choice (index 0 now resolves to `/Cam`) and dirties the hash (`Knob.cpp` ~8940 → `Node::markHashDirtyInternal`), but nothing calls `evaluate()`. No new render is requested, and only a successful cook clears USDRender's message (`USDRender.cpp` ~3974).
- Siblings with the same async index-0 pick and no evaluate: `USDComponentGeometryVariants::applyVariantMenu` (`Engine/Nodes/Scene/USDComponentGeometryVariants.cpp` ~237-270) and `USDComponentOutput::applyVariantMenus` (`Engine/Nodes/Scene/USDComponentOutput.cpp` ~1109-1129).
- Prior art for the fix: `USDApplyLook.cpp` ~291-302 calls `markHashDirty()` and then `evaluate(true, true)` after its async work.
- After a successful render, the choice knob's `_currentEntry` keeps `/Cam` even when that camera is deleted (`findAndSetOldChoice`, `KnobTypes.cpp` ~942). That is by design today (see the Camera tooltip, `USDRenderSettings.cpp` ~92-95), and the error then becomes "No camera at /Cam on the input scene." Phase 975.2 changes this for automatic picks only (see Decisions).

## Scope

**In:**
- Any async scene menu whose apply step changes the node's effective choice re-evaluates that node, so the downstream render re-runs and a stale error clears. This covers USDRenderSettings' Camera menu and both USDComponent variant menus.
- An explicit camera choice made through Python by option string also re-renders, including one that lands on the index already showing.
- An automatic camera pick follows the stage: if the automatically picked camera vanishes, the node picks the new first camera. A camera the user picked stays picked, and the error names it.
- The missing camera warning on USDRenderSettings (section below).
- Removing the camera-translate nudge from `Tests/gui/m628_textured_viewer.py`.

**Out:**
- USDRender's Settings Prim menu (`USDRender.cpp` ~737-767): it makes no automatic pick, and the render reads the stage directly.
- `SceneCameraPathKnobs` users (USDProject3D, USDProjectUV, CardProject25D, TexturePaintBase) and USDVariant: a String knob holds the value there, and the menu only displays it.
- Viewer caching of failed tiles: not seen to be involved. If a test shows it is, file a follow-up row.

**Edge cases:**
- A menu whose entries change while its effective choice stays the same (for example, a second camera added after `/Cam`): no re-evaluate, so a repopulate doesn't render twice.
- A stage with no cameras at all: the error stays, and no evaluate loop starts (the active entry stays the unsearched note, or empty).
- The camera is deleted and another attached before any render has succeeded: the active entry follows index 0, so Phase 975.1 alone fixes it.
- The camera is deleted after a successful automatic pick: Phase 975.2 moves the choice to the new first camera. After a user pick, the error "No camera at <path>" stays until the user picks again.
- Re-evaluation fires once per apply, never from inside a hash recompute. `applyCameraMenu` already runs queued on the main thread.

**Assumptions:**
- `effect->evaluate(true, true)` from the menu apply path, on the main thread, reaches USDRender and the Viewer the same way a knob edit does. P1.T1 proves it.

## Phase 975.1: Re-render when a menu changes the choice

- [x] M975.P1.T1 — Failing test: a camera added or replaced upstream clears USDRender's no-camera error
  - files: `Tests/Scene/USDRenderSettings_Test.cpp` (reuse its `connectInput` helpers ~147/~870 and the counted-viewer harness ~1300-1333; `refreshCameraMenu()` → `job->wait()` → `applyCameraMenu(job)` as at ~209), `Tests/Scene/RenderSettingsTestUtils.h`
  - approach: Build USDSphere → USDMerge → USDRenderSettings → USDRender → Viewer, then render: assert the "names no camera" persistent message. Connect a USDCamera to the merge, drive the menu refresh and apply, and pump events. Assert that a new render was requested and that USDRender's persistent message is cleared. Then disconnect the camera, connect a second USDCamera at another path, and repeat: the message clears and the render uses the new camera. Add a case for setting the Camera choice by option string to the entry already active: a render is still requested. Bundled gtest is old, so no `GTEST_SKIP`.
  - verify: The new tests build and fail on main, at the "render requested / message cleared" assertions.
  - size: M → sonnet
- [x] M975.P1.T2 — SceneMenuRefresh apply re-evaluates when the effective choice changes
  - files: `Engine/Nodes/Scene/SceneNodeAuthoring.h`/`.cpp` (`SceneMenuRefresh`, or a helper beside `syncMenu`), `Engine/Nodes/Scene/USDRenderSettings.cpp` (`applyCameraMenu`, the Camera knob's explicit-set path)
  - approach: Add a shared helper that records each affected choice knob's `getActiveEntry().id` before the apply callback runs and compares it afterwards. If any id changed, it calls `markHashDirty()` and then `evaluate(true, true)` on the effect, on the main thread, as `USDApplyLook.cpp` ~291-302 does. Route `applyCameraMenu` through it. Make a Python/option-string `set()` of the Camera choice always evaluate, even when the index doesn't change. Never evaluate when only the entries changed. Comments follow the comment-policy skill.
  - verify: The P1.T1 tests pass, and the rest of `USDRenderSettings_Test` and `USDRender_Test` passes.
  - size: L → opus
- [x] M975.P1.T3 — Route the USDComponent variant menus through the same helper
  - files: `Engine/Nodes/Scene/USDComponentGeometryVariants.cpp` (`applyVariantMenu` ~237-270), `Engine/Nodes/Scene/USDComponentOutput.cpp` (`applyVariantMenus` ~1109-1129), `Tests/Scene/USDComponentGeometryVariants_Test.cpp`, `Tests/Scene/USDComponentOutput_Test.cpp`
  - approach: Wrap both apply paths in the P1.T2 helper. In each test file, add a test that connects an upstream with variants only after the node exists, applies the menu, and asserts that the node's output names the automatically picked variant with no further edit. If code reading shows that a choice doesn't drive the output, note that in the PR and skip its test.
  - verify: The new tests fail without the wrap and pass with it, and both test files pass in full.
  - size: M → sonnet

## Phase 975.2: Automatic camera pick follows the stage

- [x] M975.P2.T1 — Remember whether the camera was picked automatically, and follow the stage when it was
  - files: `Engine/Nodes/Scene/USDRenderSettings.cpp`/`.h`, `Engine/Nodes/Scene/docs/USDRenderSettings.md`, `Tests/Scene/USDRenderSettings_Test.cpp`
  - approach: Track whether the current Camera choice came from the user or from `applyCameraMenu`'s automatic pick. Persist it with the project, for example as a hidden, non-animated boolean knob such as `cameraAutoPicked` that a user edit of Camera clears. In `applyCameraMenu`, when the pick was automatic and the active entry is no longer in the new list, set the choice to the new first camera and keep the flag set. Mark the hash dirty and evaluate through the P1.T2 helper. A user pick keeps today's behaviour. Update the Camera tooltip (~92-95) and the doc to say which picks follow the stage. Add tests for: an automatic pick of `/Cam`, then `/Cam` deleted and `/Cam2` attached, so the choice is `/Cam2` and the render succeeds; a user pick of `/Cam`, then the same topology change, so the choice stays `/Cam` and the error is "No camera at /Cam"; and a save/load round trip that keeps the flag.
  - verify: The new tests pass, and so do `USDRenderSettings_Test` and the project save/load tests.
  - size: L → opus

## Phase 975.3: Missing camera warning

Added 2026-12-26 from a finding in M781 - Light Group Authoring. With no camera chosen, or with one the stage doesn't hold, the settings node authors a render product that USD's `UsdRenderComputeSpec` drops ("Could not find camera <>", on stderr only). Every AOV ticked on the node then vanishes from the render, and nothing on the node says so. The product authoring is on F38 - Scene Authoring And Lighting's branch until that lands. The P1.T1 freshness check covers this warning too.

- ~~M975.P3.T1~~ moved to M1214 - Render Settings Missing Camera Warning. USDRenderSettings warns while its product's camera does not resolve
  - files: `Engine/Nodes/Scene/USDRenderSettings.cpp` (product authoring and the menu apply path), `Tests/Scene/USDRenderSettings_Test.cpp`
  - approach: After each menu apply and each authoring pass, check whether the chosen camera is in the latest camera list. If it isn't, or none is chosen, post a quiet warning on the node naming the problem and the path, for example "The render product names no camera, so its AOVs will not render." or "Camera /Cam is not on the input scene; the product and its AOVs will be dropped." Clear only the text this node posted, as `ImageWrangle::takeBackMessage` does. Because the warning comes from the menu apply, it updates on topology changes with no cook. Add tests for: no camera, warning shown; camera chosen, warning cleared and AOVs render; camera deleted after a user pick, warning shown again.
  - verify: The new tests pass, and so does the `USDRenderSettings_Test` suite.
  - size: M → sonnet

## Phase 975.4: GUI checks

- [x] M975.P4.T1 — GUI script for the topology repro
  - files: `Tests/gui/m975_camera_topology.py` (new; follow `Tests/gui/m628_textured_viewer.py` for the harness)
  - approach: Under Xvfb, build USDSphere → USDMerge → USDRenderSettings → USDRender → Viewer. Wait for the viewer to show the no-camera error. Connect a USDCamera to the merge and, with no other edit, wait until the viewer shows a rendered image and USDRender has no persistent error. Delete the camera, connect a new USDCamera, and wait for a clean render again. Use the regular viewer-state polling helpers. No timing assertions.
  - verify: The script passes locally against the gate AppImage through `.local/tmp/tools/gui-local.sh`, and fails against a main AppImage.
  - size: M → sonnet
- [x] M975.P4.T2 — Drop the camera-translate nudge from the M628 GUI script
  - files: `Tests/gui/m628_textured_viewer.py` (~122-125)
  - approach: Delete the comment "The error from the render that ran before a camera existed stays…" and the `param(camera, "translate").set(0.0, 0.0, 10.5)` line. Leave the rest of the script unchanged.
  - verify: The script passes locally against the gate AppImage through `gui-local.sh`.
  - size: M → sonnet

**Verification gate:** `USDRenderSettings_Test`, `USDRender_Test`, `USDComponentGeometryVariants_Test`, `USDComponentOutput_Test` and the save/load tests pass in ctest. `Tests/gui/m975_camera_topology.py` and `Tests/gui/m628_textured_viewer.py` pass in the remote gate with `--gui` (ctest alone doesn't prove a knob-driven refresh). The Feature's UAT for F56 - Delegate Render Fixes adds: build USDSphere → USDRenderSettings → USDRender, add a camera, and see the error clear with no other edit; then replace the camera and see it clear again.

## Decisions

- 2027-01-01 (natron-executor-7) — Shipped P1, P2 and P4 as PR #936 into feature/f56 (merged 1beb145d76); Phase 975.3 moved to the follow-up row M1214 - Render Settings Missing Camera Warning, blocked on F38 landing. Gates: g2 found re-picking the active camera aborted the render (fixed ce5c3b0e16); review round 1 (Claude) 3 medium 4 low, all fixed (4c3341cde3); g4 found a chosen camera at index 0 was never saved (fixed bb8a7bfe29, the camera is saved by path when chosen); g5 showed the save/load test raced the async menu refresh (test waits, 1188b18437). g6: USDRenderSettingsCameraTopologyTest 30/30 repeats with 0 FAILED; only USDRenderMoonRayTest.RerunIsIdentical failed (M1168 flake, reported via inbox); GUI scripts did not run in g6 (test job failed on that flake) and last passed in g5, the change since was test-only.

- 2026-12-30 — An automatic camera pick follows the stage (user): when the automatically picked camera vanishes, USDRenderSettings picks the new first camera. A camera the user picked stays picked, and the error names it.
- 2026-12-30 — Keep this work in M975 rather than a standalone milestone (user): it ships with F56 - Delegate Render Fixes.
- 2026-12-30 — Fix at the shared `SceneMenuRefresh` apply path rather than per node: the same async index-0 pick without an evaluate exists in USDRenderSettings and in both USDComponent variant menus.
- 2026-12-31 (natron-executor-7) — Started off feature/f56 2b9abf2ab1. Phase 975.3 waits for F38 - Scene Authoring And Lighting to land (product authoring is still on its branch); P1, P2 and P4 go first. P4.T2 resized to M (test file).
- 2026-12-31 (natron-executor-7) — P1.T1 4f1885f489 (milestone/m975-render-settings-camera-re-render): fixture USDRenderSettingsCameraTopologyTest counts currentFrameRenderRequestPosted after the apply; without GL the 'cleared' checks only prove the camera errors are gone. Uncompiled; the phase builds once with T2.
- 2026-12-31 (natron-executor-7) — P1.T2 1394b1d336: SceneNodeAuthoring::applyMenuChoices(effect, choices, apply) compares active ids around the apply and calls incrHashAndEvaluate(true, true) on a change. Re-setting the Camera by name renders: KnobChoice::setValueFromID forces the set through for knobs with setNotifiesOnReselect (Camera now sets it; the USDVariant, MtlxShaderNode type and SceneCameraPathKnobs menus already had it). Edge-case correction: before any successful render the active entry does NOT follow index 0 (getActiveEntry stores _currentEntry), so ACameraReplacedUpstreamRendersAgainThroughTheNewCamera needs P2.T1. Uncompiled.
- 2026-12-31 (natron-executor-7) — P1.T3 79339bbee6: both variant applies wrapped; tests MenuPickedVariantReevaluatesTheNode and MenuPickedDefaultVariantReevaluatesTheNode assert the hash moves on apply. Uncompiled.
- 2026-12-31 (natron-executor-7) — P2.T1 bb8ab1b3a4: hidden bool cameraAutoPicked (default true, saved only when false, out of the hash). The automatic pick blocks value-change notifications so knobChanged only sees user/Python edits, which clear the flag (the change reason can't tell them apart). Resetting Camera to default sets the flag and re-picks. Uncompiled.
- 2026-12-31 (natron-executor-7) — P4.T1+T2 52ce52d03e: m975_camera_topology.py (Storm, automatic pick) and the M628 nudge removed. Gate next, batched with M1014 - Blackbody Colour In The Working Space.
- 2027-01-01 (user, F56 UAT round 1) — Re-confirmed: a lost camera the user picked stays picked and the node errors naming it; only the automatic pick falls back. Picking another camera after the loss must always take effect (fixed: same-index pick was treated as no change).
- 2027-01-01 (user, F56 UAT round 1) — The render settings Camera control becomes the normal prim picker, filtered to cameras, instead of a drop-down. Empty = automatic pick; a picked path that is lost errors naming it.
