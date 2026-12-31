# M287 - Utility Renderer Displacement

Texture-driven displacement in Natron Utility: UsdPreviewSurface's `displacement` input (and
a scalar or vector displacement texture) applied to refined subdivision meshes along the limit
normal, with displaced bounds, recomputed normals and motion-blur support.

Go-ahead given (user, 2026-12-30): build it as part of F57 - Utility Renderer Batch. Dicing follows M289 - Utility Adaptive Subdivision: screen-space adaptive Bfr tessellation, displaced on the CPU at dice time, right after the limit evaluation in `UtilityMesh::dice()`.

## Scope

**In:**
- UsdPreviewSurface `displacement` (float, along the normal) read through the material's `displacement` terminal: a constant, or a UsdUVTexture channel with its scale, bias, fallback, wrap, UsdTransform2d and UDIM. It is applied to diced subdivision surfaces along the unit object-space limit normal, on CPU and GPU devices, in ray and raster modes.
- Dicing is M289 - Utility Adaptive Subdivision's per-edge Bfr tessellation, with rates measured on the undisplaced cage. Displacement runs on the CPU at render-pass dice time, through a host sampler that mirrors `Kernels/Texture.slang`, prefiltered by mip level from each vertex's uv footprint.
- Exact displacement bound from the texture's channel range (× scale + bias) or the constant. The dicing in-view tests are padded by it, so geometry displaced on screen from off screen is diced at the on-screen rate (the pre-displacement dicing M289 left here). Tracer bounds come from the displaced points.
- Area-weighted vertex normals recomputed from the displaced triangles at every motion sample. Each sample moves along its own limit normal: P_s + d·N_s.
- USDPreviewSurface gets a Displacement Texture (file knob plus image input, mirroring Roughness Texture) and authors `outputs:displacement` when Displacement is non-zero or textured.
- Acceptance: a displacement-mapped subdivided plane renders the displaced silhouette on both devices; no displaced geometry is clipped; deforming displaced meshes motion-blur correctly.

**Out:**
- Vector displacement. UsdPreviewSurface has no vector input, and Utility doesn't parse MaterialX.
- Bump or "Both"-style detail between vertices.
- Measuring rates on displaced edges.
- A user displacement-bound knob.
- A MaterialBuilder preview displacement terminal.
- Cycles, MoonRay and Storm changes.
- Displacing points or cages that are not diced (see Q1).

**Edge cases:**
- Toggle off or scheme `none`: no displacement (pending Q1).
- Surface-only network: no displacement, even if `inputs:displacement` is authored (as the spec and Hydra renderers do).
- Face-varying st seam: a shared vertex averages its corners' samples, so positions stay welded and nothing cracks.
- Missing st, or an unreadable texture: the texture's fallback, with the existing warnings.
- A non-finite sample counts as 0.
- Holes give no vertices to displace.
- Instances share the prototype's displacement in object space.
- Only a displacement-fingerprint change in the bound material (constant, ref, asset; a live texture's version is in its URI) re-evaluates and re-displaces, with no new tessellation.
- Cancel leaves the previous dicing whole (`halt()`).
- Unwrap renders show displaced P and N.
- leftHanded orientation follows the limit normal's winding.

**Assumptions:**
- Hydra's HdMaterialNetwork2 carries the `displacement` terminal for universal-context UsdPreviewSurface materials.
- Material sprims are synced before `_Execute` dices (as M289 assumed).

## Phase 287.1: Displacement inputs and core

- [x] M287.P1.T1 — Parse the displacement terminal into UtilityMaterialDesc (3993f77e90, milestone/m287-utility-renderer-displacement; built with the phase gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityMaterial.{h,cpp}`, `Tests/Scene/NatronUtilityMaterial_Test.cpp`
  - approach: Add `displacement` (constant) and `displacementTexture` (an index into textureRefs) as fields, not a kernel slot, so `Kernels/UtilityTypes.slang` is untouched. Read them from the UsdPreviewSurface at the displacement terminal, reusing the texture/parseSt path. Drop `displacement` from `kPreviewOtherInputs` (`UtilityMaterial.cpp:221`). Its st primvar joins the one-primvar check.
  - verify: gtests cover the constant, a texture ref (channel, scale, bias, wrap, transform), a surface-only network giving 0, and a second st primvar making the material unsupported.
  - size: M
- [x] M287.P1.T2 — Add a host texture sampler and per-image channel range (317497b187; built with the phase gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityTextures.{h,cpp}`, `Tests/Scene/NatronUtilityTexelTable_Test.cpp`
  - approach: Port `sampleBinding` from `Kernels/Texture.slang:43-154` (transformSt, wrap modes, UDIM tile, trilinear over `mips()`, channel select, scale/bias, fallback) to C++. `utilityConvertTexels` records per-channel min/max, and a helper returns |scale·v+bias| bounds per ref.
  - verify: textures generated in the test check exact texels, each wrap mode, the UDIM tile choice, the mip level against footprint, and range bounds.
  - size: M
- [x] M287.P1.T3 — Write the displacement core (5ac94fafa9; built with the phase gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityDisplacement.{h,cpp}` (new), `Engine/Nodes/Scene/Utility/CMakeLists.txt`, `Tests/Scene/NatronUtilityDisplacement_Test.cpp` (new)
  - approach: A pure function from refined points, normals, triangles and st (vertex or corner binding), the source (a constant, or a ref plus asset) and a stop check. It gives per-vertex amounts (seam corners averaged, footprint from incident uv edges), displaced points, and recomputed area-weighted normals for the frame and for each motion sample. It also gives the bound.
  - verify: gtests check that a constant moves a plane by d along N; a generated sine texture matches analytic heights and normals within tolerance; a seam vertex gets one position; NaN gives 0; a stop returns false within a batch.
  - size: L

## Phase 287.2: Dicing and mesh integration

- [x] M287.P2.T1 — Pad the dicing in-view tests by the displacement bound (44315f020c; built with the phase 2 gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityDicing.{h,cpp}`, `Tests/Scene/NatronUtilityDicing_Test.cpp`
  - approach: Add `UtilityDicingSettings::displacementBound` (object units). An edge, face or instance box grown by it that touches the view counts as on screen, in `edgeRates` and `UtilityDicingBound`.
  - verify: gtests show that a plane just below the frame with bound 0 is off-screen-rated, and with a bound reaching into view gets the on-screen rate.
  - size: M
- [x] M287.P2.T2 — Displace diced meshes at render-pass dice (6cf8d9164a; built with the phase 2 gate)
  - files: `Engine/Nodes/Scene/Utility/UtilityMesh.{h,cpp}`, `Engine/Nodes/Scene/Utility/UtilityScene.{h,cpp}`, `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`
  - approach: Add a `UtilityScene::material(path)` accessor. After each evaluate in `dice()` (both the new-tessellation and kDiceEvaluation paths), pull the refined, unbound st through `pullChannel` and apply P1.T3 to `_refinedPoints`, `_normals` and `_refinedMotion`. Load textures from `param->scene()->textures()` with a stop adapter. Store the displacement fingerprint. The render pass's pending check (`UtilityRenderPass.cpp:1015-1020`) also asks each mesh whether its fingerprint changed, which sets kDiceEvaluation. `dicingRates` passes the bound.
  - verify: gtests in NatronUtilityDisplacement_Test check that the scene points of a constant-displaced plane move; a displacement edit re-displaces with the `tessellations` stat unchanged; a diffuse-only edit doesn't re-displace; a cancel mid-displace keeps the previous points.
  - size: L
- [x] M287.P2.T3 — Extend the motion tests to displaced meshes (13bf728760; built with the phase 2 gate)
  - files: `Tests/Scene/NatronUtilityMotion_Test.cpp`
  - approach: A deforming (rotating) displaced cage has snapshot `pointSteps` equal to P_s + d·N_s at each step, with normals per step. A blurred render's silhouette spans the displaced extents at open and close.
  - verify: the suite passes.
  - size: M

## Phase 287.3: Authoring, renders, docs, GUI

- [x] M287.P3.T1 — Add a displacement texture to USDPreviewSurface and author outputs:displacement (3e81b3d780; built with the phase 3 gate)
  - files: `Engine/Nodes/Scene/USDPreviewSurface.{h,cpp}`, `Engine/Nodes/Scene/docs/USDPreviewSurface.md`, `Tests/Scene/USDPreviewSurface_Test.cpp`
  - approach: Add a Displacement Texture (knob `displacementTexture`, image input), mirroring Roughness Texture (scalar `r`, raw colour space). Connect `material.CreateDisplacementOutput()` to the shader's displacement output only when Displacement is non-zero or textured.
  - verify: gtests check the authored layer for the knob (default off), the connection, the texture network, and that zero/untextured authors no output.
  - size: M
- [x] M287.P3.T2 — Write the render integration tests (0437d23a7f; built with the phase 3 gate)
  - files: `Tests/Scene/NatronUtilityDisplacement_Test.cpp`
  - approach: An edge-on displaced plane's primId mask rises by d on the CPU and GPU devices. A plane displaced into view from below the frame shows no faceting compared with a bound-0 control (triangle stats). A closed mesh with an st seam leaves no background pixels inside its mask. Raster mode matches ray mode's silhouette.
  - verify: the suite passes.
  - size: M
- [x] M287.P3.T3 — Record the displacement golden (0485f2a645; goldens displacement_cpu/displacement_gpu recorded at the gate)
  - files: `Tests/Scene/NatronUtilityGolden_Test.cpp`, `Tests/fixtures/native-golden/NatronUtility/`
  - approach: A subdivided plane with a generated height texture, lit at a grazing angle, ray mode. A ≤256 px half-float crop per device, recorded with `--record-goldens`.
  - verify: the golden compares at the gate.
  - size: M
- [x] M287.P3.T4 — Document Utility displacement (0485f2a645)
  - files: `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: The terminal requirement; needs Subdivision Surfaces; object-space along the normal; the automatic bound; no bump; seams average.
  - verify: a text review.
  - size: M
- [x] M287.P3.T5 — Add a viewer GUI check (6216e1396c; runs in the gate)
  - files: `Tests/gui/m287_utility_displacement.py`
  - approach: Under Xvfb at 1920x1080: turn the subdivision toggle on, change USDPreviewSurface Displacement and its texture, check the viewer re-displaces with no stall, and take screenshots for F57's UAT.
  - verify: a local `gui-local.sh` pass, then the gate's `--gui` run.
  - size: M

**Verification gate:** a remote `build.sh release --tests --record-goldens --gui "Tests/gui/m287_utility_displacement.py"` (or F57's combined gate). Every NatronUtility*_Test and USDPreviewSurface_Test passes, including the displacement golden on CPU and GPU, and PR CI (debug asserts) is green. Screenshots go to F57's UAT.

## Decisions
- Only diced meshes are displaced (user, 2026-12-31). Scheme-`none` meshes and runs with Subdivision Surfaces off show no displacement.
- Vector displacement is dropped (user, 2026-12-31). Scalar along the normal only, per the UsdPreviewSurface spec.
- Branch M287 from feature/f57-utility-renderer-batch after M671 - MikkTSpace Normal Map Decoding merges there; both edit `UtilityMesh.{h,cpp}`.
- Risk to check in P3.T5: authoring `outputs:displacement` may change Storm's viewer. Hydra Cycles drops UsdPreviewSurface displacement (`build/forks/cycles/src/hydra/material.cpp` ~:226-230).
- P1.T1: `UtilityMaterialDesc::displacement` (float) and `displacementTexture` (textureRefs index, -1 = none, overrides the constant), from the `displacement` terminal's UsdPreviewSurface. A non-UsdPreviewSurface shader at that terminal is unsupported. The surface shader's own `inputs:displacement` is skipped explicitly, so a surface-only network gives 0.
- P1.T2: `utilitySampleTexture(ref, asset, uv, footprint)` mirrors the kernel's `sampleBinding` (`uv` already through `utilityTransformSt`); `utilityTextureOutputBound(ref, asset)` gives a per-output-channel |scale·v+bias| bound (it includes the fallback for UDIM or a missing asset, and 0 for black wrap); `UtilityTextureImage::channelMin/Max`.
- P1.T3: `utilityDisplace(points, normals, motion, triangles, st, source, stopped, UtilityDisplaced*)` is P2.T2's one call. On a stop every entry returns false with its outputs untouched (polled every 2^14 items). An infinite texel gives an infinite bound, passed through (that mesh always dices as on screen). Seam points weight their reads by corner count. Normal sign follows the undisplaced faces' agreement with the input normals. Single-threaded.
- P2.T1: the view planes are pushed out in clip space by bound × sqrt(stretch) rather than growing boxes. Padded-only geometry is rated at its plain eye distance. `UtilityDicingBound` / `pixelsPerUnitBound` take a trailing `displacementBound`; the callers (`UtilityMesh.cpp` ~:807, `UtilityRenderPass.cpp` ~:941 comparison) are left for P2.T2.
- P2.T2: each mesh resolves its material's displacement every frame (`syncDisplacement`, parallel in `diceMeshes`). A changed constant, texture ref, asset or bound sets kDiceRates|kDiceEvaluation, so it re-displaces with no new tessellation. `_displaced` updates only after a completed dice, and a stop ends in `halt()`. Adds `UtilityRenderDelegate::stopFlag()` and `UtilityScene::material(path)`. Watch: `AStopWhileDisplacingKeepsThePreviousPoints` stops by timing (1.5× a measured evaluation), which could flake; make it deterministic if it does. Cage-fallback meshes are padded but not displaced.
- P3.T1: reused the existing `displacement` knob; new `displacementTexture` knob plus image input "Displacement" (index 5, input count 6); `outputs:displacement` is authored only when the value is non-zero or animated, or textured. MaterialX/Cycles networks get no displacement wiring.
- 2026-12-31 — PR #927 round 1 (Claude, opus; Codex exec failing): 1 high, 5 medium, 5 low. Fixed in d0784688cc:
  - The stop test is now deterministic, using a poll hook.
  - The dead DicingKey bound comparison is removed; edits re-dice through syncDisplacement.
  - Only UsdPreviewSurface materials are displaced.
  - The displacement texture is no longer uploaded to the GPU.
  - Mips are built with the stop flag.
  - GUI waits now require a stale→current transition.
  - Doc wording fixed.
  Declined: finding 10. Coverage is checked by box-filtered alpha, not the primId mask; with opaque materials and alpha-0 background that equals hit coverage, and the primId AOV is unfiltered. Deferred: finding 6 → M1207 - Lazy Texture Channel Range Scan.
- 2026-12-31 — Round 2 (Claude, opus): 0 high, 0 medium, 4 low. Fixed 3; declined building mips only for the tiles a mesh reads (it would need an st-range walk first, and the build can be cancelled). Gate 53034506155 then found an endless re-dice: the round-1 move of the displacement texture out of textureRefs let `WavefrontShadeTables::updateMaterials`'s `retainOnly` drop it every frame, so `syncDisplacement` reloaded it under a new pointer and re-diced. Fixed in febf07caee by keeping it, with regression test `ATexturedDisplacementDoesNotReDiceWhenNothingChanged`.
