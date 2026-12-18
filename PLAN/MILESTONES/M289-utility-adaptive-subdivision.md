# M289 - Utility Adaptive Subdivision

Screen-space adaptive dicing for Natron Utility's subdivision surfaces. Each patch is refined to a target edge length in pixels, with an off-screen and motion-aware rate, instead of M284 - Utility Renderer Subdivision's uniform level. It is the base for M287 - Utility Renderer Displacement. Utility moves to the subdivision model Cycles and MoonRay got in M494 - Delegate Subdivision (user, 2026-11-22; `PLAN/DECISIONS/2026-11-22-delegate-subdivision-model.md`): a `Subdivision Surfaces` toggle, off by default, after which every mesh whose scheme is not `none` is a subdivision surface diced to the dicing settings. The level setting, the `natron:subdivLevel` primvar and the viewer `refineLevel` precedence go, with no backward compatibility.

## Scope

**In:**
- Screen-space adaptive dicing for Utility subdivision surfaces, on CPU and GPU devices, in ray and raster modes.
- Cycles' knob names from M494 - Delegate Subdivision: `subdivisionSurfaces` (default off), `dicingRate` (pixels per edge), `maxSubdivisionLevel`, `adaptiveSpace`, `dicingCamera`; plus `offscreenDicingScale`, and `maxSubdivTriangles` redefined as a scene-wide cap.
- Every mesh whose scheme is not `none` subdivides when the toggle is on.
- Acceptance: close geometry is finer and distant geometry coarser, with no cracks; render time follows screen coverage, not cage size × level.
- Remove `subdivLevel`, the `natron:subdivLevel` primvar and the viewer `refineLevel` precedence outright.

**Out:**
- Displacement and pre-displacement dicing (M287 - Utility Renderer Displacement).
- GPU-side tessellation.
- Coarsening by motion speed.
- Per-prim dicing primvars beyond the one rate multiplier.
- Cycles and MoonRay changes (M494 - Delegate Subdivision).
- GeoSubdivide.

**Edge cases:**
- Scheme `none` is never diced. Loop is diced natively as triangles and is not converted to Catmull-Clark.
- Holes, creases, corners and face-varying seams follow Bfr's rules. When Bfr cannot build a face's surface, the mesh renders as its cage with a warning naming it.
- Geometry behind the camera or outside the frustum uses `offscreenDicingScale` × the rate at its distance.
- With no camera (UV unwrap, RayGenUv), dicing falls back to Object space. Orthographic cameras use the projected length with no 1/z.
- Instanced meshes get one tessellation per prototype, at the finest rate over the instances' bounding boxes.
- Motion: rates are the maximum over every shutter sample of the camera and the points, so every sample shares one topology.
- Interactive camera moves: rates are quantised to powers of two, and a mesh re-dices only when a quantised edge rate changes. Re-dicing can be cancelled, so the viewer never stalls.
- A scene over the triangle budget coarsens uniformly and warns once.

**Assumptions:**
- Bfr in OpenSubdiv 3.7.0 handles Loop, face-varying data and shared tessellation boundary points as its documented samples show.
- The render pass state camera is valid at `_Execute`, after every rprim sync.
- UtilityScene can take a geometry's triangles after sync, before the BVH or raster buffers are built. If it freezes geometry at sync, P2.T3 needs a scene hook and grows.

## Phase 289.1: Bfr dicer core

- [x] M289.P1.T1 — Replace UtilitySubdivRefinement with a topology-keyed Bfr surface cache
  - files: `Engine/Nodes/Scene/Utility/UtilitySubdiv.{h,cpp}`
  - approach: Build `Bfr::SurfaceFactory` output (vertex, varying and face-varying surfaces per cage face) once per topology plus face-varying channel set. Cache it with the existing budget, stats, stop check and job sharing. Remove the levels, `fitLevel`, `estimateTriangles`, `kMaxLevel` and the uniform stencils.
  - verify: gtests cover a cache hit on point edits, a cancel returning Stopped within one poll, and byte accounting.
  - size: L
- [x] M289.P1.T2 — Tessellate with per-edge rates and weld shared edges
  - files: `Engine/Nodes/Scene/Utility/UtilitySubdiv.{h,cpp}`
  - approach: Run `Bfr::Tessellation` per face from the given edge rates and an interior rate. Evaluate cage vertices and edge points once and index them globally, so shared edges get identical vertices. Outputs are the limit points and normals, triangles, the coarse face per triangle, face-varying triangles, and varying and face-varying interpolation (the same API shape as today's). Loop uses the triangle parameterisation. Faces run in parallel, with a stop check per batch.
  - verify: P1.T4's tests.
  - size: L
- [x] M289.P1.T3 — Write the edge-rate function
  - files: `Engine/Nodes/Scene/Utility/UtilityDicing.{h,cpp}` (new)
  - approach: A pure function from cage edge endpoints, mesh transforms per motion sample, a dicing-camera snapshot (view-projection per shutter sample, resolution, ortho flag), the rate, space, max level, off-screen scale and per-mesh multiplier, to integer edge rates quantised to powers of two. It also gives a cheap triangle estimate.
  - verify: gtests check that rates are monotonic in distance, Object vs Pixel space, the off-screen scale, the max-level cap, and the maximum over motion samples.
  - size: M
- [x] M289.P1.T4 — Write the core gtests
  - files: `Tests/Scene/NatronUtilitySubdiv_Test.cpp`
  - approach: A closed Catmull-Clark mesh with mixed edge rates is watertight (every edge used twice). Loop is diced. Face-varying seams stay split. Creases are kept.
  - verify: the suite passes at the gate.
  - size: M

## Phase 289.2: Hydra integration and settings

- [x] M289.P2.T1 — Replace the level settings with the dicing settings
  - files: `Engine/Nodes/Scene/Utility/UtilitySubdiv.h`, `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp`, `Engine/Nodes/Scene/UtilitySettings.cpp`
  - approach: Add the keys and knobs from Scope, with Cycles' defaults, ranges and tooltips adapted to Utility. Grey out the dicing knobs while the toggle is off, as `CyclesSettings.cpp` does. Labels are readable script names.
  - verify: a settings gtest checks knob names and defaults, and that `subdivLevel` is gone.
  - size: M
- [x] M289.P2.T2 — Strip the level logic from UtilityMesh; sync only builds surfaces
  - files: `Engine/Nodes/Scene/Utility/UtilityMesh.{h,cpp}`
  - approach: Delete `subdivLevel()` and the primvar and refineLevel precedence. Reshape `syncSubdivTopology` to get the Bfr surfaces when the toggle is on and the scheme is not none, then mark the mesh as needing a dice. Primvars ride the next dice.
  - verify: the Subdiv tests compile and pass with the toggle on and off.
  - size: L
- [x] M289.P2.T3 — Dice at render-pass execute with the camera
  - files: `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`, `UtilityRenderParam`, `UtilityMesh.cpp`, `UtilityScene`
  - approach: Snapshot the dicing camera (the `dicingCamera` sprim, or the pass camera) for each shutter sample. Re-dice, in parallel, the meshes whose quantised rates changed, and push points, normals and primvars into UtilityScene before the BVH and raster upload. A setting change marks only subdivided meshes. A cancel leaves the previous tessellation in place.
  - verify: P3.T2's tests.
  - size: L
- [x] M289.P2.T4 — Add the scene-wide triangle budget
  - files: `Engine/Nodes/Scene/Utility/UtilityRenderPass.cpp`, `UtilityDicing.cpp`
  - approach: Sum the per-mesh estimates. Over `maxSubdivTriangles`, scale the rate up uniformly, dice once and warn once. This also bounds GPU VRAM.
  - verify: a gtest with a huge cage under a small budget stays under it and warns.
  - size: M
- [x] M289.P2.T5 — Dice motion and instances from one tessellation
  - files: `Engine/Nodes/Scene/Utility/UtilityMesh.cpp`, `UtilityInstancer.cpp`
  - approach: Evaluate each coarse motion sample on the shared tessellation. Instanced prototypes take the finest rate over their instances.
  - verify: NatronUtilityMotion_Test is extended to diced motion blur.
  - size: M

## Phase 289.3: Tests, golden, docs, GUI

- [x] M289.P3.T1 — Port the old level tests
  - files: `Tests/Scene/NatronUtility{Subdiv,Golden,Motion,Purpose,Raster}_Test.cpp`, `Tests/Scene/USDRenderPreviewRefraction_Test.cpp`
  - approach: Switch the `kUtilitySettingSubdivLevel` uses to the toggle and rate. Delete the primvar and refineLevel tests.
  - verify: the suite passes.
  - size: M
- [x] M289.P3.T2 — Write the integration gtests
  - files: `Tests/Scene/NatronUtilitySubdiv_Test.cpp`
  - approach: Near and far copies of one cage, where the near one has more triangles (from stats). A dense and a sparse cage at equal screen size give similar counts. A crack check finds no background pixels inside a closed mesh's primId mask, on CPU and GPU devices. Cancelling a huge cage returns quickly. With the toggle off the cage renders. A refineLevel change has no effect.
  - verify: the suite passes.
  - size: M
- [x] M289.P3.T3 — Record the Utility golden
  - files: `Tests/Scene/NatronUtilityGolden_Test.cpp`, `Tests/fixtures`
  - approach: Two Catmull-Clark spheres, one near and one far, against a contrasting backdrop in ray mode. The near silhouette is smooth and the far one faceted, with no cracks. A ≤256 px half-float crop per device, recorded with the gate's `--record-goldens`. It replaces the level goldens.
  - verify: the golden compares at the gate.
  - size: M
- [x] M289.P3.T4 — Update docs and tooltips
  - files: `Engine/Nodes/Scene/docs/USDRender.md`
  - approach: Utility joins the shared subdivision section. Describe dicing, the off-screen scale and the budget, and note that Loop is native here.
  - verify: a text review.
  - size: M
- [x] M289.P3.T5 — Add a GUI check for the viewer
  - files: `Tests/gui/m289_utility_dicing.py`
  - approach: Under Xvfb at 1920x1080: turn the toggle on in the viewer, change the refine level (nothing changes), orbit the camera (it re-dices with no stall), and take screenshots for sign-off.
  - verify: a remote `--gui` run, with the screenshots sent to the user.
  - size: M

**Verification gate:** a remote `build.sh release --tests --appimage --record-goldens --gui "Tests/gui/m289_utility_dicing.py"`. Every NatronUtility*_Test passes, including the near/far golden on CPU and GPU. The user approves the screenshots, and PR CI (debug asserts) is green.

## Decisions

- 2026-12-17: Dicing uses OpenSubdiv's Bfr per-face surfaces with per-edge-rate tessellation (opus consultant, natron-executor-5). Far::PatchTable feature-adaptive patches and a dicer over M284's uniform stencils were rejected. Bfr gives crack-free shared edges, native Loop, memory that follows screen coverage, and cancellation per batch of faces. PatchTable patches meet at unequal sizes around extraordinary vertices, which leaves cracks to stitch by hand. Uniform stencils grow 4^level before any culling. Bfr is in the image's OpenSubdiv 3.7.0. GPU tessellation stays out.
- 2026-12-17: Dicing runs at render-pass `_Execute`, which has the real camera. `UtilityMesh::Sync` has none.
- 2026-12-17 (user): the per-mesh override is `primvars:natron:dicingRate`, a multiplier on the scene Dicing Rate (2 = twice as coarse).
- 2026-12-17: Phase 1 (025b27c675) built at gate 1 (run 50085967287) and all its new tests passed. `NatronUtilityGoldenTest.TexturedSubdivision{Cpu,Gpu}` moved because Bfr evaluates exact limit points where the old code used refined-cage points (7% of pixels at silhouettes, depth up to 0.4%). That is expected drift, re-recorded with `--record-goldens` at the milestone gate.
- 2026-12-17: gate 4 (run 50136106357) passed ctest 1421/1421, and the GUI rerun (run 50148279054) passed 46/0. The near/far CPU golden accepts colour within 1e-5 and depth within 2.5 ulps, because goldens are recorded on one runner and compared on another, and Embree picks its instruction set at runtime. PR #698 is open; screenshots were sent to the user for sign-off.
- 2026-12-17 (user): screenshots approved. Merged as d48f7f402a (PR #698).
