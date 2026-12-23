# M989 - Component Thumbnail Camera Exposure

A USDComponentOutput thumbnail rendered through a scene camera exposes the same way for every renderer. From natron-executor-5's inbox entry of 2026-12-21, found in the review of M367 - USD Camera Exposure (PR #747): the thumbnail request (`Engine/Nodes/Scene/USDComponentOutput.cpp`, about lines 1834-1857) sets no exposure scale and leaves Storm's own exposure compensation on, so a camera that authors exposure is exposed by Storm and not by Cycles or MoonRay, and the same thumbnail differs greatly between renderers. Predates M367. Found by reading the code, not reproduced.

## Scope

**In:**
- One helper shared with USDRender that, for a `HydraRender::Request` and a camera, sets `exposureScale` from `CameraExposureOps::read()` and turns Storm's `enableExposureCompensation` setting off (USDRender does both in `readSetupCamera` ~2852 and `readRenderSetup` ~3085 of `Engine/Nodes/Scene/USDRender.cpp`).
- Using it in the thumbnail request, with a test per renderer (Storm, Cycles, MoonRay; Natron Utility once M986 - Natron Utility Camera Exposure lands, otherwise recorded as unscaled).

**Out:**
- The thumbnail's own display grade, and thumbnails with no scene camera (scale 1).

**Edge cases:**
- Thumbnails render with `transparentBackground` settings (`USDComponentOutput.cpp` ~1855): the helper must add to those settings, not replace them.
- The thumbnail cache key must include the exposure so an edit to the camera redraws it.

**Assumptions:**
- Confirmed in the code (main 93424c738d): the request at USDComponentOutput.cpp ~1834-1865 has no `exposureScale` and no exposure-compensation setting. Unverified: whether the thumbnail's camera is a USD prim the helper can read (`scene.camera` is a path; the stage is in `scene.payload`).

## Phase 989.1: Shared helper and the thumbnail

- [ ] M989.P1.T1 — Failing test: the thumbnail's exposure differs by renderer
  - files: `Tests/Scene/USDComponentOutputThumbnail_Test.cpp` (new, or the existing USDComponentOutput test file if one covers thumbnails), `Tests/CMakeLists.txt`
  - approach: an emissive card seen by a camera with exposure -2; render the thumbnail under Storm, Cycles and MoonRay (each behind its own skip helper) and assert each thumbnail's light is the unexposed render times 2^-2 within a loose bound. Fails on Storm today (its compensation is on) and on the others (scale 1).
  - verify: fails for the missing scale; names the renderer in the failure.
  - size: M
- [ ] M989.P1.T2 — Share one exposure helper with USDRender and use it in the thumbnail
  - files: `Engine/Nodes/Scene/CameraExposure.h/.cpp` (or `HydraRenderImpl.h` beside the Request), `Engine/Nodes/Scene/USDRender.cpp` (~2852, ~3085), `Engine/Nodes/Scene/USDComponentOutput.cpp` (~1834-1865)
  - approach: add `applyCameraExposure(HydraRender::Request*, const UsdStageRefPtr&, const SdfPath& camera, UsdTimeCode)` that sets `request->exposureScale` and, for Storm (`RenderDelegates::isStorm`), sets `enableExposureCompensation` false in `request->settings`. Call it from USDRender's two sites and from the thumbnail after `transparentBackground`. Keep USDRender's output bit-identical (its existing exposure tests must stay green).
  - verify: the T1 tests pass; `CameraExposure_Test` and the USDRender exposure tests are unchanged.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh fast --tests`, PR CI green. Not applicable: GUI bench or GUI script.
