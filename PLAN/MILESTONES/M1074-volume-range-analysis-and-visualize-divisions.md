# M1074 - Volume Range Analysis And Visualize Divisions

Size M. Deps: none inside F35. Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers. Source: the M896 - Pyro Redesign Audit, Proof And UAT control audit (2026-12-25); the user decided every gap is added to F35 (user, 2026-12-25). Design: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md` (microsolver input-chain shape, M882 - Pyro Microsolver Interface). Reference control lists: `.local/docs/houdini/nodes/dop/*.md` (private; never named in code/docs). A port means every control: list each control, its default and behaviour.

## Goal
Restore the value-range controls (user, 2026-12-25: "add back the visualize stuff"). (1) Compute Min Max Values: no node reports a volume's value range; VDBAnalysis has gradient, curvature, laplacian, closest point, divergence, curl, magnitude and normalize only. Add a way to compute a grid's min/max (VDBAnalysis operator or a Compute button) that range knobs can use. (2) VolumeVisualize: add Compute Range (fill the range from the field's min/max) and the guide divisions control (knob-map rows 224-225, `computeGuideRange`, `guideDivisions`); today it has a plain Range and no divisions.

## Scope
**In:**
- `geoVDBValueRange()`: one min/max over a grid's active values (tiles count once); scalars give their value range, vector grids the range of their lengths; threaded and abortable.
- VDBAnalysis operator **Min Max**: puts float primitive attributes `<grid>_min` and `<grid>_max` (e.g. `density_min`; user 2026-12-25) on each VDB it selects and leaves the grid alone.
- VolumeVisualize **Compute Range** (`computeRange`): fills Range from the first grid Group matches, using the input last rendered at the current frame; worker thread, Range set on the main thread (as PyroSolver's Compute buttons).
- VolumeVisualize **Override Divisions** (`overrideDivisions`, default off; user 2026-12-25) and **Divisions** (`divisions`, 3 ints, default 40 40 40, min 1). When on, Plane, Points and Vectors sample the grid trilinearly at cell centres spread over the world bounds of the active voxels instead of one sample per voxel. Plane uses its two axes; vectors are one cell long at the top of Range; Bounds ignores it.
- PyroSolver's keyed background-job table moves into a shared helper VolumeVisualize also uses (no behaviour change).
- Docs: VolumeVisualize.md and VDBAnalysis.md.
**Out:**
- Compute buttons on USDVolumeMaterial ranges (no volume input; would need its own milestone).
- Old Shape Guide controls (knob-map rows 211-218), replaced by Export Guide Field on the shaping nodes.
- Contour or band divisions in the ramp (the old code never had them).
**Edge cases:**
- No input rendered at the current frame, no grid matched, or no active voxels: Range is kept and an info message names the reason.
- Pressing again while a compute runs replaces the older job; a job is cancelled when the node is destroyed.
- SDF grids: Compute Range still fills Range, but SDFs keep ignoring Range when drawing.
- Non-finite voxels are skipped; a grid with nothing finite counts as not found.
- Bool/mask grids: Min Max skips them with a note in VDBNotes; Compute Range treats them as not found.
- Grid names that aren't valid attribute names are sanitised the way other VDB nodes do; an empty grid name uses `volume`.
- Divisions above the voxel count upsample; samples outside active voxels are skipped.
**Assumptions:**
- `Engine/Nodes/Geometry/*.cpp` is a GLOB without CONFIGURE_DEPENDS (`Engine/CMakeLists.txt:93`), so new files need a reconfigure.

## Phase 1074.1: Shared range compute
- [ ] M1074.P1.T1 — geoVDBValueRange() over VDB grids
  - files: `Engine/Geo/GeoVDB.{h,cpp}`, `Tests/Native/GeoVDBRange_Test.cpp` (new)
  - approach: `bool geoVDBValueRange(const openvdb::GridBase&, std::array<double,2>* range, const GeoVDBAbortFunc& = {})`, dispatching on float, double, int, Vec3f/d (length for vectors); LeafManager parallel reduce plus one pass over active tiles; abort polled once per leaf; false on empty, all-non-finite or bool grids. Model the contract on `pyroComputeRange` (`Engine/Geo/Pyro/PyroControlField.cpp:167`).
  - verify: gtest for scalar voxels and a tile, vector lengths, NaN skipped, empty grid false, abort returns false.
  - size: M
- [ ] M1074.P1.T2 — Shared keyed background jobs
  - files: `Engine/Nodes/NodeBackgroundJobs.{h,cpp}` (new), `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`
  - approach: move cancel/start/end/cancelAll (`PyroSolver.cpp:376-420`, map at `PyroSolver.h:757`) into a small class with `startRangeJob(button, rangeKnob, compute(cancelled, range), missing, post)` on QThreadPool, weak refs only, knob set on the main thread (generalises `PyroSolver.cpp:2964-3045`).
  - verify: `PyroForceNodes_Test` ComputeRangeReadsTheSolverTheChainFeeds unchanged and passing.
  - size: M

## Phase 1074.2: Node controls
- [ ] M1074.P2.T1 — VDBAnalysis Min Max operator
  - files: `Engine/Nodes/Geometry/VDBAnalysis.{h,cpp}`, `Engine/Nodes/Geometry/docs/VDBAnalysis.md`, `Tests/Native/VDBAnalysisMinMax_Test.cpp` (new)
  - approach: append eVDBAnalysisOperatorMinMax (fix the range check at `VDBAnalysis.cpp:355`); write `<grid>_min`/`<grid>_max` primitive attributes through geoVDBValueRange; leave grids alone; hide Output Name/Custom Name for this operator; note grids with no range.
  - verify: gtest on a two-VDB detail (density + temperature) checks `density_min/max` and `temperature_min/max` per primitive and that grids are untouched.
  - size: M
- [ ] M1074.P2.T2 — VolumeVisualize Compute Range
  - files: `Engine/Nodes/Geometry/VolumeVisualize.{h,cpp}`, `Tests/Native/VolumeVisualizeRange_Test.cpp` (new)
  - approach: renderGeometry (`VolumeVisualize.cpp:276`) stores the input pointer plus time under a mutex; a hash-exempt "Compute Range" button after Range; knobChanged starts the job through P1.T2's helper over the first grid `volumeGuideGridsOf(input, group)` matches.
  - verify: gtest renders once, presses the button, processes events, checks Range equals the grid's min/max; pressing before any render keeps Range and posts info.
  - size: M
- [ ] M1074.P2.T3 — VolumeVisualize Override Divisions and Divisions
  - files: `Engine/Geo/VolumeGuides.{h,cpp}`, `Engine/Nodes/Geometry/VolumeVisualize.{h,cpp}`, `Tests/Native/VolumeGuides_Test.cpp`
  - approach: `bool overrideDivisions; std::array<int,3> divisions{40,40,40}` in VolumeGuideSettings; drawPlane/drawPoints/drawVectors (`VolumeGuides.cpp:201-328`) gain a sampled path over the world bounds of evalActiveVoxelBoundingBox (BoxSampler, active-voxel test, existing mappers); point pscale half a cell, vector length one cell. Knobs: Divisions not animated, display max 200, enabled only when override is on. Output stays geometry data (no draw-time effect).
  - verify: gtests: 4×3 plane quads on a known grid; per-voxel output unchanged when off; vector length equals one cell.
  - size: M

## Phase 1074.3: Docs and GUI check
- [ ] M1074.P3.T1 — Docs and GUI script
  - files: `Engine/Nodes/Geometry/docs/VolumeVisualize.md`, `Tests/gui/m1074_volume_range_divisions.py` (new, modelled on `Tests/gui/m891_volume_visualize.py`)
  - approach: document the three controls; the script presses Compute Range on the volume-sphere fixture and waits for Range to change, then turns on Override Divisions at 10 10 10 and checks the plane's bounds match the active bounds.
  - verify: passes under Xvfb; KnobLabels_Test passes.
  - size: M

**Verification gate:** ctest green (GeoVDBRange, VDBAnalysisMinMax, VolumeVisualizeRange, VolumeGuides, PyroForceNodes, KnobLabels); `Tests/gui/m1074_volume_range_divisions.py` and `Tests/gui/m891_volume_visualize.py` pass under Xvfb; docs updated; labels equal readable script names.

## Decisions
- 2026-12-25: Override Divisions defaults off (user). Min Max attributes are named `<grid>_min` / `<grid>_max` (user). The old Divisions was a sampling resolution, not colour bands.
- 2026-12-25: ships in one combined PR with M1070-M1075 (one PR CI, merge commit, per-milestone review), user.
