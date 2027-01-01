# M924 - Dicing Camera Motion Samples

Follow-up from M289 - Utility Adaptive Subdivision, review finding #10 (natron-executor-5, 2026-12-17, change-request).

A named Dicing Camera dices from its current-frame transform only, because Hydra's `HdCamera` keeps no transform samples. The render camera already takes the maximum rate over the shutter. This milestone gives the Utility delegate its own camera sprim that records transform samples (as `UtilityMesh` does for points), so a moving dicing camera also dices at the maximum over the shutter.

Acceptance sketch:
- A Dicing Camera that moves across the shutter interval dices at the maximum subdivision rate over the shutter, like the render camera does.
- A static Dicing Camera renders exactly as before.

## Scope

**In:**
- A Utility-delegate camera sprim that records transform samples, following the way `UtilityMesh` records point samples.
- Dicing from the maximum rate over the shutter samples.

**Out:**
- Changing the render camera's existing shutter handling.

**Assumptions:**
- Confirmed at elaboration (see Decisions): the Utility delegate can register its own camera sprim type without breaking named-camera lookup.

## Phase 924.1: Camera sprim with transform samples

- [x] M924.P1.T1 — Add `UtilityCamera`, an `HdCamera` that records its transform over the shutter, and create it for camera sprims
  - files: Engine/Nodes/Scene/Utility/UtilityCamera.h (new), Engine/Nodes/Scene/Utility/UtilityCamera.cpp (new), Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp (`CreateSprim`, include), Tests/Scene/NatronUtilitySubdiv_Test.cpp
  - approach: Subclass `HdCamera` and override `Sync`. Copy `*dirtyBits` first, call `HdCamera::Sync`, then, if the copy has `HdCamera::DirtyTransform` and `GetId()` is not empty, resample following `UtilityPrimvars.cpp:297-316`: the interval is `utilityMotionShutter(*sceneDelegate->GetRenderIndex().GetRenderDelegate(), kUtilitySettingCameraMotionBlur)`, then `SampleTransform(id, open, close, &samples)`, then `utilityMotionTimes`, then `utilityTransformAt` at each time. Keep a `std::vector<GfMatrix4d>` of the transforms, left empty when all samples are equal or the shutter is closed. Expose it as `const std::vector<GfMatrix4d>& transformMotion() const` (empty when the camera holds still within the Camera Motion Blur shutter). `CreateSprim` returns `new UtilityCamera(sprimId)` for `HdPrimTypeTokens->camera` (`UtilityRenderDelegate.cpp:979-980`). `GetSupportedSprimTypes` does not change. Engine/CMakeLists.txt GLOB_RECURSEs `Nodes/*.cpp`, so the new files need no CMake edit. Sampling is a few matrices per dirty camera, so no cancel checks are needed. The bundled gtest is old: no `GTEST_SKIP`.
  - verify: A new `TEST(NatronUtilitySubdivRender, ADicingCameraRecordsItsTransformOverTheShutter)` uses the `SubdivRender` fixture, with the shutter `(0, 1)` set through `kRenderDelegateUtilityShutterSetting` before the first render. After one render, `UtilityRenderDelegate::lastLive()`'s render index `GetSprim(camera, /DicingCam)` is a `UtilityCamera`. Its `transformMotion()` holds more than one transform when `xformOp:translate` has time samples at 0, 0.5 and 1. It is empty when the translate is a default value, and empty when Camera Motion Blur is off. The existing `NatronUtilitySubdiv*`, `NatronUtilityDicing*`, `NatronUtilityMotion*` and `USDRender*` tests still pass.
  - size: M

## Phase 924.2: Dice the named camera over the shutter

- [x] M924.P2.T1 — Dice a named Dicing Camera at each of its shutter samples, and test that a near approach mid-shutter raises the rate
  - files: Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp (`diceMeshes`, ~:980-1003), Tests/Scene/NatronUtilitySubdiv_Test.cpp
  - approach: In `diceMeshes`, resolve the named camera as today, then `dynamic_cast<const UtilityCamera*>`. Compute the framed `projection` once, as today. If `transformMotion()` is non-empty, push `t.GetInverse() * projection` for each `t` and do not push the frame's matrix. Otherwise push exactly today's `dicing->GetTransform().GetInverse() * projection`. Replace the "Hydra holds only the camera's frame" comment at :992. Leave the render-camera branch (:1004-1013) and `UtilityDicing` untouched. `edgeRates` already takes the maximum over the samples and runs under `stopRates`, so cancelling stays prompt.
  - verify: A new `TEST(NatronUtilitySubdivRender, AMovingDicingCameraDicesAtItsNearestApproachWithinTheShutter)` sets Pixel space and a shutter of `(0, 1)`. The render camera is still, with a cube far in front of it. `/DicingCam` starts at the render camera's position at time 0, is close to the cube at 0.5, and is back at the start at 1. Expected: `kUtilityStatTriangleCount` equals the count for a still Dicing Camera at the close pose, and is greater than the count for a still one at the start pose. With Camera Motion Blur off, the count equals the start-pose count (today's behaviour). The T1 test and the existing dicing and subdivision tests pass.
  - size: M

- [x] M924.P2.T2 — Test that a still Dicing Camera renders bit-identically
  - files: Tests/Scene/NatronUtilitySubdiv_Test.cpp
  - approach: Add `TEST(NatronUtilitySubdivRender, AStillDicingCameraRendersAsBefore)`. Use the same cube scene in Pixel space with shutter `(0, 1)`, pixel samples 1 and a fixed seed. Author `/DicingCam` twice, once with a default-valued translate and once with equal time samples at 0 and 1, and render each. Expect identical `kUtilityStatTriangleCount` and a bit-identical colour AOV (exact equality, no tolerance). Also compare both against the same scene with Camera Motion Blur off, which takes the old single-matrix path. If that leg differs only because Camera Motion Blur changes how the render camera is traced, compare only the triangle count there, and say so in a comment. No new golden files. Old gtest: `TEST`/`EXPECT_*` only.
  - verify: Passes in the remote release ctest. It would fail if a still camera pushed more than one view-projection or changed the framed matrix.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including the three new `NatronUtilitySubdivRender` tests and the existing `NatronUtilityDicing*`, `NatronUtilitySubdiv*`, `NatronUtilityMotion*` and `USDRender*` suites; then PR CI green on the head commit.

## Decisions

- 2026-12-31 — Elaborated at claim (natron-executor-4, opus consultant). The Utility delegate returns a `UtilityCamera : HdCamera` for `HdPrimTypeTokens->camera` (`UtilityRenderDelegate.cpp:979-980`, today `new HdCamera`). This is safe, which confirms the Scope assumption:
  - `HdRenderIndex::GetSprim(typeId, id)` is keyed by type token, not by class (`hd/renderIndex.h:365`).
  - The named-camera lookup does `dynamic_cast<const HdCamera*>` (`UtilityRenderPass.cpp:986`), and the Hdx tasks `static_cast` to `HdCamera` (`hdx/renderSetupTask.cpp:279-281`, `hdx/simpleLightTask.cpp:179-180`).
  - Other delegates build their own sprims.
  - `HdCamera::Sync` is virtual (`hd/camera.h:126`) and cleans `*dirtyBits` (`hd/camera.cpp:83`, `:358`), so the subclass copies them first.
- 2026-12-31 — Samples are taken in Sync with `SampleTransform` over `utilityMotionShutter(delegate, kUtilitySettingCameraMotionBlur)`, the same recipe as `UtilityPrimvars.cpp:297-316`. They are empty when the camera is still, the id is empty, or Camera Motion Blur is off, matching the render camera (`HydraRenderImpl.cpp:5806`). Sampling once is enough: a new shutter remakes the engine (`HydraRenderImpl.cpp:3988-3991`).
- 2026-12-31 — The dicer is reused unchanged. `UtilityDicingCamera::viewProjections` is already one matrix per sample (`UtilityDicing.h:70-76`), and `edgeRates` takes the largest rate over every mesh-sample × camera-sample pairing (`UtilityDicing.h:112-127`). A still camera pushes exactly today's single matrix, so its `DicingKey` and rates do not change.
- Risks noted at elaboration:
  - No existing test sets a named Dicing Camera, so the tests author one.
  - Animated projection parameters are still taken at the frame.
  - Turning Camera Motion Blur off may change render-camera tracing, so P2.T2 falls back to comparing triangle counts only.
- 2026-12-31 — Merged into feature/f57-utility-renderer-batch as 186fe03efa (PR #934). Full release gate 1917/1917 (run 53064926880); review-fix targeted gate green (run 53071370403). Review round 1 (Claude opus): 0 high, 1 medium, 4 low, all test-side; fixed with re-sync, frame-relative shutter and held-camera tests. An absolute still-camera triangle count was not added.
