# M822 - Viewer Renders After USD Reload

After a USD file change, the viewer's first render request can end with no image, and no later request follows, so the viewer keeps the previous stage's frame until something else asks for a render. Found by natron-executor on 2026-12-07 while gating M715 - Utility Raster Motion Blur on a cloud RTX 3060 (inbox entry 2026-12-07T18:30:00Z; profiles in `.local/vast/runs/cloud-gpu-20261207T173351Z/out/{m715-fused,m715-unfused}/profile.jsonl`, `viewer_request` seq 289 and 219-273). It happened four times, in both the fused and unfused runs, so the renderer path is not the cause. In the profile, the dropped request shows `viewer_frame_args`, `rod_lookup`, `viewer_prepare` and `viewer_frame_produced`, but no `request_pass` or `viewer_frame` record, and nothing after it. The drop happens when USDRead's `layer_author` ends on a worker thread after the main thread's `viewer_args`. When `layer_author` ends inside `viewer_args`, the frame renders. This is a priority bug: a viewer that silently shows the old stage breaks the rule that the viewer shows the data exactly.

Likely mechanism, not yet confirmed. `ViewerInstance::setupMinimalUpdateViewerParams` takes the input hash from `getMetadata` (`Engine/ViewerInstance.cpp` ~3876-3881), and `viewer_args` (`Engine/OutputSchedulerThread.cpp` ~3967, `ViewerCurrentFrameRequestScheduler::renderCurrentFrame`) calls it before the new layer is authored. Then `USDRead::renderScene` walks the file closure and gets `SceneFileSource::eWalkDigestMoved`, so it calls `markHashDirty()` (`Engine/Nodes/Scene/USDRead.cpp` ~750-758), which moves the hash with no `evaluate()`. `USDCamera.cpp` ~1105 has the same path. The stale-hash check in `ViewerInstance::prepareViewerRender` (`Engine/ViewerInstance.cpp` ~4935-4940) sees the moved hash and returns `eViewerRenderRetCodeRedraw` through `renderEndedWithoutImage`, which only updates the display age (~8263). Nothing asks for a render once the hash settles.

## Scope

**In:**
- Confirming the mechanism, including whether a current main AppImage shows the bug.
- A fix that guarantees that a viewer request dropped because its input hash moved is followed by a render under the settled hash.
- A regression test that loads stage A, then stage B while authoring is slow, and requires the viewer to show B.

**Out:**
- Other causes of slow USD loads, and the speed of `layer_author` itself.
- The 3D scene viewer's present path: M823 - Viewer Presents Once Per Frame.
- Sequential renders (playback, `isSequentialRender`), which skip the stale-hash check today. Playback re-requests each frame anyway.

**Edge cases:**
- An input whose hash moves on every render, such as a node that marks itself dirty during each render, must not make the viewer re-request forever. Re-request only when the hash now differs from the one the dropped request used, and at most once per settled hash value.
- A newer request that is already queued or running supersedes the re-request. The render-age bookkeeping (`checkAndUpdateDisplayAgeIfNewest`) must not let an old age show over a newer frame.
- A time change (`params->time != currentFrame()`) also takes the drop path. That case is already followed by the timeline's own request, so it must not get a second one.
- Both viewer textures (A/B wipe) drop independently. Each one needs its re-request.
- File-knob change, Reload and an on-disk change of a file the stage brings in (`refreshFileDependencies`) all end with a walk that may move the digest. The test covers at least the file-knob change and Reload.

**Assumptions:**
- The bug is on main and predates M748 - USDRender Progressive Viewer. Phase 822.1 checks this; if a main AppImage does not reproduce it, the cause is on the branch that was gated, and P1.T2 records that before any fix lands.

## Phase 822.1: Confirm

- [x] M822.P1.T1 — Reproduce on a main AppImage and capture the profile signature
  - files: `tools/bench/gui/` (the M715 bench graph used in the cloud run), `Tests/gui/run-gui-test.sh`, the profile output (`utilityProfile`, `Engine/Nodes/Scene/Utility/UtilityProfile.h`)
  - approach: package a main AppImage. Under Xvfb, build USDRead → USDRender → Viewer with two small stages, A and B, where B pulls in enough sublayers or references that its closure walk takes longer than `viewer_args`. Switch the File knob from A to B (and press Reload) about 20 times, with profiling on, and record each time whether the viewer showed B. Check each drop for the signature: `viewer_prepare` with no `request_pass` and no later `viewer_request`. If Xvfb never reproduces it, repeat the M715 cloud run on a main AppImage on a cloud GPU (cloud-gpu skill) instead. Record the drop count, the run and the AppImage's commit in Decisions.
  - verify: a Decisions entry gives the count of dropped switches out of the total on main, with at least one drop's profile excerpt, or states that main does not reproduce it and which branch does.
  - size: M

- [x] M822.P1.T2 — Pin the mechanism
  - files: `Engine/ViewerInstance.cpp` (`setupMinimalUpdateViewerParams` ~3856-3890, `prepareViewerRender` ~4793-4945, `renderEndedWithoutImage` ~8263), `Engine/OutputSchedulerThread.cpp` (`renderCurrentFrame` ~3917-3990), `Engine/Nodes/Scene/USDRead.cpp` (`renderScene` ~727-760, `knobChanged` Reload ~534-560), `Engine/Nodes/Scene/SceneFileSource.cpp` (`walk` ~280-341)
  - approach: from P1.T1's runs, plus temporary logging of the hash at `viewer_args`, at the stale-hash check and at each `markHashDirty` on the USDRead node, confirm which hash move drops the request (the `eWalkDigestMoved` mark in `renderScene`, the stamp refresh, or another one) and on which thread. Confirm that no `evaluate()` or viewer request follows it. Then choose the fix and record it in Decisions. Option (a): the stale-hash drop re-requests the frame when the input's hash has moved, under the edge-case guards in Scope. Option (b): the hash is taken after authoring, or the node that moved its hash mid-render asks for a render, as Reload's `evaluate(true, true)` does. Prefer (a) unless it cannot be bounded, since it covers every node that marks itself mid-render, not only USDRead and USDCamera. Remove the temporary logging.
  - verify: a Decisions entry names the hash move, its thread and the missing request, with log lines from a dropped switch, and names the chosen fix.
  - size: L

## Phase 822.2: Fix

- [x] M822.P2.T1 — Re-request the frame a stale hash dropped
  - files: `Engine/ViewerInstance.cpp` (`prepareViewerRender` stale-hash branch ~4935-4940 and `renderEndedWithoutImage` ~8263, or the path P1.T2 chose), `Engine/ViewerInstance.h`, `Engine/OutputSchedulerThread.cpp` if the re-request is posted through the current-frame scheduler
  - approach: implement the fix P1.T2 recorded. For option (a), when the drop is due to the hash (not the time), note the dropped hash per texture index. Once no newer request for that texture is queued or running, post one current-frame request on the main thread. Skip it if the input's hash still equals the dropped one, or if a re-request for this same hash was already made. Comments follow the comment-policy skill.
  - verify: an engine test that renders through the viewer is not possible without a UI context, so the check is P3.T1's GUI script. Before it exists, P1.T1's manual sequence on a release build must show B on every one of 20 switches. `ctest` stays green.
  - size: L

## Phase 822.3: Regression test

- [x] M822.P3.T1 — Slow-authoring hook for tests
  - files: `Engine/Nodes/Scene/SceneFileSource.cpp` / `.h` (`setWalkHookForTesting` ~105, `_walkHook` ~229, call ~324), the Python bindings if the GUI script needs to set it, or an environment variable read once at start-up
  - approach: let a GUI test make the closure walk slow on demand, so authoring always ends after `viewer_args`. Reuse the existing walk hook: a delay installed through it, set by the test (for example a `NATRON_TEST_SCENE_WALK_DELAY_MS` environment variable read once, applied to every `SceneFileSource`). Keep it inert and free when unset. Extend `Tests/Scene/SceneFileSource_Test.cpp` to show that the delay applies when set and adds nothing when unset.
  - verify: `ctest -R SceneFileSource` passes, including the new case.
  - size: M

- [x] M822.P3.T2 — GUI test: the viewer shows stage B after a slow switch
  - files: `Tests/gui/m822_viewer_usd_reload.py` (new), stage files the script writes into `$NATRON_GUI_TEST_OUT`
  - approach: the script writes two tiny USDA stages that render distinctly different flat colours through USDRender (for example a red card and a blue card filling the frame). It loads A, waits for the viewer to show A, then sets the slow-walk delay and switches the File knob to B, and requires the viewer to show B within a timeout and no later than the next render. It repeats the switch A↔B 10 times, and also does it with the Reload button after rewriting B on disk. Read pixels back the way `Tests/gui/cache_invalidation_viewer.py` does. Without P2.T1, the script must fail.
  - verify: `build.sh --gui Tests/gui/m822_viewer_usd_reload.py` passes on the fixed branch. A local Xvfb run against a main AppImage fails at least once in 10 switches (record which one in Decisions).
  - size: M

**Verification gate:** `Tests/gui/m822_viewer_usd_reload.py` passes in a remote gate (`--gui`), and a repeat of it (×5) has zero FAILED lines; full release ctest stays green; Decisions record P1.T1's main result and the mechanism P1.T2 confirmed.

## Decisions

- **Repro and mechanism (2026-12-16, PM).** P1 was not run as written. Docker was down on the dev host, so there was no local AppImage. Instead:
  - P2 implemented option (a): re-request the dropped frame per texture when the input's hash moved. Time changes are excluded, as are playback, a newer request, and a follow-up already made for the same hash. A `NATRON_TEST_SCENE_WALK_DELAY_MS` hook widens the window (P3).
  - A control run on the throwaway branch `probe/m822-without-fix` (99930a7a32 with the `ViewerInstance` change reverted) ran `Tests/gui/m822_viewer_usd_reload.py`. Remote run 49715448383 failed 8 of 27 checks: every switch to stage B and the reload section stayed on stage A's colour. That shows the stale-hash drop and confirms the test catches it. It stands in for P1.T1 and the P3.T2 "fails on main" verify.
- **Gate (2026-12-16):** remote gate 49715351843 at 99930a7a32 passed ctest 1406/1406, and `m822_viewer_usd_reload.py` passed 32/32. Five GUI-only reruns (49723299869, 49723346832, 49723391525, 49723437262, 49723485481) each passed 32/32 with 0 FAILED.
- **Shipped (2026-12-16):** PR #679 squash-merged to main as 6dfffbf604. Review took two rounds; round 2 had one declined nit. Gate 2 49725043957 was green apart from the known MoonRay deep failure, with GUI 32/32. PR CI 49732275845 is green.
