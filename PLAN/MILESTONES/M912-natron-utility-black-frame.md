# M912 - Natron Utility Black Frame

natron-executor-6 found a scene that Natron Utility renders entirely black during M749 - USDRender Settings Freshness. The scene has three parts:
- a `Cube` (size 2) with only `primvars:displayColor` and no material;
- a `DistantLight` at the stage root, intensity 3;
- a camera with no authored optics, at z=10.

It was rendered through USDRender on Scene Default, which resolves to Natron Utility on the CPU on CI's llvmpipe. A build from before M749 renders it black too (control run 49918733291). By contrast, m822's Mesh card under a DomeLight with an authored camera does render (`Tests/gui/m822_viewer_usd_reload.py` ~79-91). M749 moved its fixture to that card, so the black scene is in no test today.

Nothing in the code obviously explains it:
- With no material bound, `UtilityMaterialDesc::fallback()` (`Engine/Nodes/Scene/Utility/UtilityMaterial.cpp` ~565-575) shades from displayColor.
- Distant lights are supported (`UtilityLight.cpp`), and a CPU distant-light test passes (`Tests/Scene/NatronUtilityLights_Test.cpp` `ADistantLightAtNormalIncidenceGivesIrradianceOverPi` ~607).
- A root DistantLight shines along -Z onto the cube's +Z face, which the camera sees.

This milestone bisects the differences between the black scene and the working one. It then fixes the renderer, or documents the case if the black frame is correct.

## Scope

**In:**
- A gtest that renders the reported scene through `HydraRender::render` with `renderer = kRenderDelegateUtilityId` on the CPU, through the stage camera. It also renders variants, each changing one factor:
  1. `Cube` → an equivalent `Mesh` box;
  2. the unauthored camera → authored `focalLength`, `horizontalAperture`, `verticalAperture` and `clippingRange`;
  3. the stage camera (`request.camera` set) → a free camera of the same frustum (`request.camera` empty);
  4. `DistantLight` alone → plus a dim DomeLight;
  5. the delegate's default render mode (Raster) → Ray.
- A fix for each factor that turns out to cause the black frame. If a factor's black frame is correct USD behaviour, a sentence in `Engine/Nodes/Scene/docs/USDRender.md` says so, and the test asserts the documented result.

**Out:**
- Headlight behaviour. `Request::headlight` stays off unless asked for, and a scene without lights renders lit surfaces black, as `AStageWithoutLightsIsBlackWhereSurfacesShow` (~621) asserts.
- The GPU path, beyond running the same test on it when a device is present.
- M749's GUI fixture, which keeps its mesh card.

**Edge cases:**
- **More than one factor causes black:** each gets its own fix. The full scene must render lit once all of them land.
- **The cube's displayColor is `constant`, not `vertex`:** the fallback shader must read either interpolation.
- **An unauthored `clippingRange` (default 1-1000000):** with the camera 10 units away, the cube sits inside it. A degenerate projection would come from `cameraFrustum` (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~5045) or `setEngineCamera` (~5069-5101), or from the delegate's use of `renderPassState` (`Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp` ~1185-1190).

**Assumptions:**
- UsdImaging turns a `Cube` into a `mesh` rprim, which is the only rprim type Natron Utility supports (`UtilityRenderDelegate.cpp` `GetSupportedRprimTypes` ~747-752). This comes from USD's implicit-geometry adapters and has not been checked in this repo.
- Scene Default resolves to Natron Utility when no render settings name a delegate (`RenderDelegates::sceneDefaultFallback`, `Engine/Nodes/Scene/RenderDelegates.cpp` ~190).

## Phase 912.1: Bisect

- [x] M912.P1.T1 — Gtest of the black scene and its single-factor variants (bc04ccc75c; see Decisions)
  - files: new `Tests/Scene/NatronUtilityBlackFrame_Test.cpp`, `Tests/CMakeLists.txt` (register it as the other `NatronUtility*` suites are)
  - approach:
    - Model the render on `shownThroughTheHost` in `Tests/Scene/NatronUtilityPurpose_Test.cpp` (~143-167): `ScenePayload` via `SceneOps::appendLayer`, then `HydraRender::cameraFrustum`, then `HydraRender::render`. Also set `request.camera` to the camera path, as USDRender does.
    - Build each stage from a usda string in an anonymous layer, with the reported values. For the light, copy the `distantLight()` helper's form (~150), with no rotation and intensity 3.
    - Parameterise over the five variants in Scope plus the unchanged scene, with `INSTANTIATE_TEST_CASE_P`. This is the bundled old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
    - Each case expects the pixel at the cube's centre to be non-black: luminance above 0.05 for displayColor 0.8 under intensity 3. Print the centre colour and `result.primPaths` hits, so a black frame can be told apart from a frame with no geometry.
    - Run on the CPU device. Also run on the GPU device when `WavefrontGpu::missingSupport` is empty.
  - verify: A remote gate runs the suite. The PM records in `## Decisions` which variants render black and which factor they share. Failing cases are expected at this point: they are the repro P2.T1 fixes.
  - size: M

## Phase 912.2: Fix or document

- [x] M912.P2.T1 — Fix the factor the bisect names, or document it (ebd2aecaa9; documented, see Decisions)
  - files: depends on the bisect.
    - Cube or displayColor: `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, the mesh rprim sync and primvar reading in `Engine/Nodes/Scene/Utility/`, `Kernels/ShadeHit.slang` (~168-182), `Kernels/Surface.slang` (~33-35).
    - Camera: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`cameraFrustum` ~5045, `setEngineCamera` ~5069), `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp` (~1185).
    - Light: `Engine/Nodes/Scene/Utility/UtilityLight.cpp` (distant handling ~268).
    - Raster mode: `Kernels/RasterShadeAccumulate.slang`.
    - Expected behaviour: `Engine/Nodes/Scene/docs/USDRender.md`.
  - approach:
    - Fix the cause in the renderer, so the stage camera, CPU and GPU all draw the lit cube, and keep every other Natron Utility suite's results unchanged.
    - If the black frame is correct USD behaviour, add one plain sentence to `USDRender.md` saying what the user must author, and change that variant's expectation to the documented result, with a comment saying why.
    - Don't add a headlight or a default light.
  - verify:
    - Every case of `NatronUtilityBlackFrame_Test` passes, or matches its documented expectation.
    - `ctest -R 'NatronUtility|USDRender'` passes, and the Natron Utility goldens are unchanged. Re-record only rounding-level diffs, and only with a stated reason.
  - size: L

**Verification gate:**
- A remote gate passes: `tools/ci/remote/build.sh release --tests`, including `NatronUtilityBlackFrame_Test` and every `NatronUtility*` suite.
- PR CI (debug) is green.
- If the fix changes what users see, a screenshot of the reported scene rendered in USDRender is shared with the user before sign-off.

## Decisions

- 2026-12-16 — Reported pre-existing: a pre-M749 control run (49918733291) renders the scene black. M749 switched its fixture to a mesh card modelled on m822 and filed this (natron-executor-6).
- 2026-12-31 — P1.T1 bisect result (bc04ccc75c, run 53035698197): only PlusDome renders lit. Every other case, on CPU and GPU, Raster and Ray, stage and free camera, and Cube and Mesh alike, hits /Cube at depth 9 with 0 lit pixels. The centre comes out at 5.96e-5 instead of about 0.76 (3 × 0.8 / π). So the shared factor is the root DistantLight. Geometry, camera and render mode are not involved. The ratio, about 7.8e-5, is close to the solid angle of the default 0.53° DistantLight cone (about 6.7e-5 sr). Suspect: the delegate treats the DistantLight's intensity as radiance over its cone without UsdLux's distant-light normalisation.
- 2026-12-31 — P2.T1 diagnosis (opus): the black frame is correct UsdLux behaviour. The default `inputs:normalize = 0` makes a DistantLight's intensity a radiance (nits) over its cone, so the delivered light scales with π·sin²θmax. That is about 6.7e-5 at the default 0.53°. Sources: usdLux schema.usda, intensity ~200-235 and normalize ~257-345. Pixar's hdEmbree (`_EvalDistantLight`) and the Cycles Hydra delegate (light.cpp) do the same; only Storm ignores the angle. Natron Utility (`Wavefront.cpp:384-390`, `Lights.slang:225-237`) already matches. Per Scope, this is documented, not fixed: USDRender.md gains a sentence on normalize, and the test asserts the documented result. A normalized variant asserts the lit result. A new lights test checks that normalized distant lights are angle-invariant. No goldens change, since every existing distant light uses angle 0.
- 2026-12-31 — PR #930 rounds 1-2 (Claude, opus). Round 1 found a real, older bias: `1.0 - cosMax` in float in Lights.slang, 0.25% low at 0.53° and a delta light about 1e7× too bright below about 0.028°. Fixed in a13a41795d with a versine from the host, and the tolerance tightened back to 1e-3 down to 0.01°. Round 2's lows were fixed in 7c18a225fe; its golden-shift finding needed nothing, since the full gate 53047202502 stayed green. Merged into feature/f57 as f7012246b6.
