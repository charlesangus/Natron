## Pending

### 2026-12-21 — Wrangle and KernelGraph onto the shared group component
- type: change-request
- refs: M633
- from: natron-executor-2

New milestone, after M483 - Particle Kernel Graph Node merges (it changes these files): move `GeoWrangle` and `GeoKernelGraph` onto `GeoGroupKnobs` from M633 - Shared Geometry Group Selection (`Engine/Nodes/Geometry/GeoGroupKnobs.{h,cpp}`, `Engine/Geo/GeoGroupSelection.{h,cpp}`). User decision (2026-12-21, recorded in M633's Decisions): their Group becomes a pattern and an unknown name selects nothing, like every other geometry node. Update their tests for that; add both to `Tests/Native/GeoGroupNodes_Test.cpp`'s parametrised cases, and extend those cases to every node moved in M633 (PR #743 review finding: the parametrised test covers only Transform, AttribCreate, Peak and Delete). Deps: M633, M483.

### 2026-12-21 — m600_nodes_selection Scene Graph failure is on main too
- type: change-request
- refs: M907
- from: natron-executor-2

`Tests/gui/m600_nodes_selection.py` fails "[scene graph] the Scene Graph lists the grid's prim" (33 PASS, 1 FAIL). Seen in M633 - Shared Geometry Group Selection gate g2 (run 50745632540) and reproduced on a main-based build without M633 (local Xvfb, 6c41e82382 AppImage). Same family as M907 - Main GUI Script Failures' `m337_spreadsheet_geo.py` "[scene graph] the Scene Graph lists the grid's scene" (also failed in that gate); add it to M907. Gate g2 also had `NatronUtilityRasterPart4` pass only on retry.

### 2026-12-21 — retry flakes in M633 - Shared Geometry Group Selection gate g1
- type: change-request
- refs: M633
- from: natron-executor-2

Gate g1 (release, 097be2fced): `NatronUtilityGoldenTest` (shard 1) and `NatronUtilityRasterPart4` (shard 2) failed and passed on retry. M633 adds only new geometry-group files. Route to the current flakes milestone.

### 2026-12-20 — USDRenderSettings camera choice does not re-render
- type: change-request
- refs: M628
- from: natron-executor-2

Found while writing M628 - Texture Budget For Small Devices' GUI check (`Tests/gui/m628_textured_viewer.py`). Build USDCard + USDCamera + USDLight → USDMerge → USDRenderSettings → USDRender → Viewer. The first render runs before the stage offers a camera and shows "The render settings prim at /Render/rendersettings names no camera to render through." Once the Camera menu fills, the node auto-selects /Cam (and setting it explicitly by option string does the same), but no new render is triggered, so the viewer keeps the stale error until something upstream changes. The test nudges the camera's translate to force a render. New milestone: a camera choice, explicit or automatic, on USDRenderSettings invalidates the downstream render; then drop the nudge from the M628 script.

### 2026-12-20 — MoonRay deep fog failure in M628 - Texture Budget For Small Devices gate g2
- type: change-request
- refs: M958
- from: natron-executor-2

Gate g2 (run 50683213507, release, 15bd968d97): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed and failed again on rerun. M628 touches only the Storm texture budget, not MoonRay. Same family as M958 - MoonRay Deep Fog Test Flakes; add to its evidence.

### 2026-12-20 — retry flakes in M628 - Texture Budget For Small Devices gate g1
- type: change-request
- refs: M628
- from: natron-executor-2

Gate g1 (run 50676211369, release, 1edb599a2b) ctest shard 1: `NatronUtilityRasterPart4` and `NatronUtilitySamplingDelegate` failed and passed on retry. M628 changes only the Storm texture budget (GpuTextureBudget/StormTextureBudget), not the Natron utility renderer. Route to the current flakes milestone.


### change-request — 2026-12-18 — natron-executor-3
- refs: M317
Two keyer edge behaviours to decide, plus a cleanup, found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3):
- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. Should it pass through unchanged, per the scene-linear "values pass through" rule?
- ColorDifferenceKeyer turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- On a blue screen, ColorDifferenceKeyer gives infinite white (and negative infinite white) a NaN alpha, because the colour difference is inf − inf. Should a NaN difference key nothing?
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers". Delete it.


### 2026-12-20T12:00:00Z — info
- refs: M879
- from: cat-plan drain (split from a 2026-12-20 entry by natron-executor-4 that also named M500, now done)
- M500 - USDProject3D Lens Maps (done, merged into F34 - Scene Lens Distortion) made small additive edits in `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (a lens-map `LiveTextureSource` kind, baked in `prepare()`) and `Gui/SceneViewport.cpp` (prepares downstream lens-map sources in the sync worker). M879 - Texture Painting UAT Round 2 also lists these files. Expect textual conflicts only; whichever of F34 and M879 lands second resolves them.

### 2026-12-20T22:30:00Z — flake
- from: nightly investigation (PR #740)
- `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed in a release ctest. The check at `Tests/Scene/USDRenderMoonRay_Test.cpp:3517` expected `worstDeep <= 1.5 * repeatDeep + 2e-3`; the actual values were 0.0596319 and 0.0231442. That was Nightly dispatch run 50676174643 (job 156371396360), on branch `ci/nightly-link-memory`. The same test passed on the same code in run 50662302849. The noise bound looks too tight for a stochastic render. It will now gate the nightly beta publish, so a flake here skips that night's release.

### 2026-12-21T02:00:00Z — info
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50689003638 (release ctest), four cases aborted with "FAIL: the GPU dispatch hung": `NativeEdgeInputsGpuTest`, `NativeWarpGpuTest`, `NativeWarpGpuChainTest` and `Rows/EdgePolicyMatrixTest`. The cause is configuration. `release.yml` ran ctest without `ci.yml`'s `GALLIUM_OVERRIDE_CPU_CAPS=avx`, so llvmpipe JIT-compiled for AVX-512 and hung. #740 copies `ci.yml`'s ctest environment into `release.yml` and Nightly. No code follow-up is expected unless these cases recur once that is in.

### 2026-12-21T05:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50700500288 (release ctest, with `ci.yml`'s ctest environment), `USDRenderMoonRayTest` and `USDRenderMoonRayDeepTest` failed in the parallel run and passed on the serial retry. Together with the 2026-12-20 `OpacityOnlyDrawsNoLight…` entry, this suggests the MoonRay noise bounds are too tight under `ctest -j4` load.

### 2026-12-21T07:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50731069658, these failed in the parallel ctest run and passed on the serial retry:
  - release job: `NatronUtilityGoldenTest`, `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`;
  - GPU-off job (first run of the GPU-off tests): `USDRenderMoonRayTest`, `USDShaderTweakCyclesTest`.
- Same run, GPU-off job: `NativeColorWarpGpuTest.OnlyColourPixelsGoToTheDevice` failed deterministically (it expects `canRenderOnGpu` true without a GPU backend). Fixed on #740 by compiling it only with `NATRON_HAVE_GPU`.

### 2026-12-21T10:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50742501264 (both jobs green), these failed in the parallel ctest run and passed on the serial retry: release job `USDRenderMoonRayTest`; GPU-off job `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`. The MoonRay render tests have now retried in four consecutive Nightly runs.
