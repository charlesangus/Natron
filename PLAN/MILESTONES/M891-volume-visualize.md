# M891 - Volume Visualize

Size M. Deps: none.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds a general `VolumeVisualize` node in the VDB group that draws a slice plane, points, vectors or bounds for any VDB grid. The code is generalised from round-1 `PyroGuides.cpp` into new engine code; it never edits `PyroGuides.*`, which M884 deletes.

## Scope
**In:**
- `Engine/Geo/VolumeGuides.{h,cpp}`.
- A node with Group (grid pattern), Mode (Plane/Points/Vectors/Bounds), Plane Axis/Offset, Range, Color Ramp and Guides Only, output as display geometry.

**Out:**
- Producing solver debug fields (M887).

**Edge cases:**
- Level sets: the plane shows the SDF sign.
- Vector grids in Plane mode: magnitude.
- Several grids: one guide per matching grid, offset and labelled.
- An empty grid: nothing drawn, no error.

## Phase 891.1: Engine and node
- [x] M891.P1.T1 — VolumeGuides engine
  - files: `Engine/Geo/VolumeGuides.{h,cpp}` (new, generalised from `Engine/Nodes/Pyro/PyroGuides.cpp`), `Tests/Native/VolumeGuides_Test.cpp` (new)
  - approach:
    - Take `GeoVDBGridBaseConstPtr` and settings, with no solver types.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: each mode gives the expected primitive and point counts for a known 16³ grid.
  - size: M
- [x] M891.P1.T2 — VolumeVisualize node
  - files: `Engine/Nodes/Geometry/VolumeVisualize.{h,cpp,reg.inc}` (new), docs, `Tests/gui/m891_volume_visualize.py` (new)
  - approach: Pass the input through and add guide geometry; Guides Only drops the input. Labels are the readable script names.
  - verify: under Xvfb, a VDBRead fixture's slice, vectors and bounds show in the viewer. Screenshots go to the user.
  - size: M

**Verification gate:** full ctest green including `VolumeGuides_Test`; `Tests/gui/m891_volume_visualize.py` passes under Xvfb; screenshots approved.

## Decisions
- 2026-12-19: T1+T2 implemented in 11cda38ea6 (milestone/m891-volume-visualize); gate 1 running. Implementer choices: Plane Offset is 0–1 across the active voxel range; several grids are offset side by side along X; guides carry `guideGrid` (points) and `name` (prims) with the grid name; level sets ignore Range and centre the band on the ramp; Plane mode includes inactive voxels at the background value; unsupported value types draw Bounds only with a warning. Ramp painter copied from PyroBakeVolume (anonymous namespace; PyroBakeVolume is deleted later).
- 2026-12-19: Codex round 1 (6 findings) all fixed; gate 4 (0aed465370) green: full ctest + m891_volume_visualize. PR #723 ready; screenshots sent to the user (approval collected at the F35 UAT if not before).
- 2026-12-19 — PR CI 50536575760 green (after the F35 knob-label fix merged in); squash-merged #723 into feature/f35-pyro as 3ef186e8be. Screenshots (plane, vectors, bounds) were sent; approval collected at the F35 - Pyro UAT.
