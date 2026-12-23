# M986 - Natron Utility Camera Exposure

Offline Natron Utility renders from USDRender apply the camera's exposure scale once, so they match what the 3D viewer shows and what Storm, Cycles and MoonRay write. From natron-executor-5's inbox entry of 2026-12-21, found while building M367 - USD Camera Exposure: M367 left Utility out because F7 - Natron Utility Core was meant to apply it, but USDRender has no exposure code for Utility, while the viewer already scales Utility frames (M365 - Delegate Display Transform). The shared helper is `CameraExposureOps::read()` in `Engine/Nodes/Scene/CameraExposure.h` (M367).

## Scope

**In:**
- Setting `request.exposureScale` for Natron Utility in `USDRender::readSetupCamera` (`Engine/Nodes/Scene/USDRender.cpp` ~2851 skips it when `renderer == kRenderDelegateUtilityId`).
- The three Utility output paths: CPU frames, GPU device frames (`HydraRender::recordDeviceWindow`, `HydraRenderImpl.cpp` ~6216) and deep samples (`USDRender::renderDeep`, which already multiplies light channels by `request.exposureScale` at ~3569).
- Light AOVs only, through `AovLayers::isLight`, as for the other renderers; alpha, depth, ids and normals stay unscaled.
- The line "Natron Utility ignores the camera's exposure." in `Engine/Nodes/Scene/docs/USDRender.md` (~124).

**Out:**
- Cameras that author no exposure (scale 1: nothing changes).
- The viewer's own Cam Exp display path (`Gui/SceneViewport.cpp`); it must not apply the scale a second time to a frame USDRender already exposed.

**Edge cases:**
- Double exposure: confirm which Utility frames the viewer scales (M365) and that an exposed USDRender frame is not scaled again there.
- Changing only the camera's exposure must invalidate the cached frame (the CPU entry clears on a changed `exposureScale`, `HydraRenderImpl.cpp` ~4026; the device-frame cache must too).
- Infinite light values keep the clamped treatment `exposed()` gives them (`HydraRenderImpl.cpp` ~3365).

**Assumptions:**
- Confirmed in code (main 93424c738d): the Utility exclusion at USDRender.cpp:2851, the deep scaling at :3569, the CPU readback scaling at HydraRenderImpl.cpp:3678 and :4832. Unverified: whether Utility CPU frames pass through those readbacks, and where the device path would apply the scale (the GPU pack shader at ~2116 has an `exposureScale` uniform, which may be Storm-only).

## Phase 986.1: Exposure for every Utility path

- [ ] M986.P1.T1 — Failing tests: Utility renders ignore a camera's exposure
  - files: `Tests/Scene/USDRenderUtilityExposure_Test.cpp` (new), `Tests/CMakeLists.txt`
  - approach: follow `Tests/Scene/USDRenderPreviewRefraction_Test.cpp` (fixture, `RenderSettingsTestUtils::configure`, `renderNodePlanesDirect`). One scene with an emissive card and a camera with `exposure = -3`. Tests: CPU colour of the Utility render equals the same scene with no exposure times 2^-3 within 1e-3 (RGB), alpha equal; GPU device frame the same (skip via the existing GPU-available helper, as `NatronUtilityGolden_Test.cpp` does); a deep render's light channel scales and its alpha does not; a `depth` plane is unchanged. They fail on main.
  - verify: the tests build and fail on the exposure ratio only.
  - size: M
- [ ] M986.P1.T2 — Apply the scale on the CPU and deep paths
  - files: `Engine/Nodes/Scene/USDRender.cpp` (`readSetupCamera` ~2851), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (Utility readback ~3678)
  - approach: drop the Utility exclusion so `request.exposureScale = CameraExposureOps::read(camera, active->time).scale` for every renderer. Trace a Utility CPU frame from `HydraRender::render` to confirm it goes through the readback that multiplies by `entry.exposureScale` for `AovLayers::isLight` planes; if the Utility engine returns frames by another route, scale there with `exposed()`. Check the deep path takes the scale (`renderDeep` ~3569).
  - verify: the CPU and deep tests of T1 pass.
  - size: M
- [ ] M986.P1.T3 — Apply the scale to GPU device frames
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`recordDeviceWindow` ~6216-6467 and the device-frame cache key), `Engine/Nodes/Scene/Utility/` kernels only if the scale must be applied on the device
  - approach: scale the colour plane (`ePlaneColor`) the Utility device path copies to `args.output`, for light colour only; include `exposureScale` in the device-frame reuse check so an exposure edit re-renders. Prefer a single multiply in the existing copy over a new kernel.
  - verify: the GPU test of T1 passes on a GPU host; note in the PR that lavapipe CI cannot run it if it skips there, and attach a local GPU run.
  - size: L
- [ ] M986.P1.T4 — Viewer double-exposure check and docs
  - files: `Gui/SceneViewport.cpp`, `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: read how the viewer applies the camera exposure to a Utility frame (M365) and whether it reads a USDRender output; if an exposed frame could be scaled twice, make the viewer skip the scale for frames that already carry it. Replace the doc line with the new behaviour (light AOVs of Utility are exposed like the other renderers).
  - verify: Xvfb check that a Utility USDRender viewed in the 2D viewer and the same camera in the 3D viewer show the same pixel value (screenshots to the user).
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green; GPU run of the T1 device test on a GPU host; Xvfb screenshots of T4 for the user. Not applicable: GUI bench (no `Gui/NodeGraph*`, `Gui/NodeGui*`, `Gui/Edge*`, `Engine/Knob*` or `Engine/NodeGroup*` change).
