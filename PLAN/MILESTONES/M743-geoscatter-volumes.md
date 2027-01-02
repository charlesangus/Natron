# M743 - GeoScatter Volumes

Second member of F48 - Scatter Toolkit. GeoScatter scatters into VDB volume primitives with density
proportional to the field value, as Houdini's Scatter does.

Code (2026-12-03; F22 - Native VDB has landed):
- `Engine/Geo/GeoVDB.h` (`GeoVDBGrid`, ~88). Sampling exists only file-local in
  `Engine/Geo/GeoVolumeKernelBinding.cpp` (~278-312: `GridReader`, `TypedGridReader<GridT>` with
  `tools::BoxSampler` / `PointSampler`).
- GeoScatter after M742 - GeoScatter Houdini Parity.
- Houdini: `.local/docs/houdini/nodes/sop/scatter.md` (Scatter on Voxels Independently, Use Area for 2D
  Volumes, cube-root radii for volumes).

## Scope

**In:**
- VDB float grids as scatter sources: density per unit volume × field value (negative → 0), × Density
  Scale and Density Attribute (prim attribute on the volume).
- Scatter on Voxels Independently; Use Area for 2D Volumes.
- Relax inside the volume (radius from the cube root of density), clamped to active voxels.
- Prim num / prim uvw (voxel-space position) / density / radius / id outputs and attribute transfer
  (prim and detail attributes; the sampled field as a point attribute named after the grid).
- Mixed inputs (polygons + curves + volumes) scatter in one pass.

**Out:**
- SDF-interior convenience: SDFs are treated as field values exactly like Houdini (interior negative →
  no points); convert with VDB Convert first.
- Vector grids as density.

**Edge cases:**
- Empty or all-negative grid: no points, no error.
- Huge sparse grids: iterate active tiles/voxels only, never densify.

## Decisions

- 2026-12-03 — Match Houdini on SDFs (planner, from "match houdini, basically"): the field value is the
  density; no special SDF mode.

## Phase 743.1: Volumes

- [x] M743.P1.T1 — Public VDB sampler
  - files: `Engine/Geo/GeoVDBSampler.{h,cpp}` (new), `Engine/Geo/GeoVolumeKernelBinding.cpp`,
    `Engine/CMakeLists.txt`, `Tests/GeoVDBSampler_Test.cpp` (new)
  - approach: move `GridReader`/`TypedGridReader` out of the kernel binding into a public header
    (trilinear and nearest sample, index/world transforms, active voxel iteration) and make the binding
    use it unchanged.
  - verify: the existing volume-kernel tests pass unchanged; new gtests sample a known grid at voxel
    centres and midpoints.
  - size: M

- [x] M743.P1.T2 — Volume scatter
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: each active voxel contributes expected count = density × voxel volume × max(field, 0)
    (area for 2D volumes when enabled); place points uniformly in the voxel with rejection by trilinear
    field value; Voxels Independently seeds per voxel coordinate; works under Force Total Count and Max
    Point Limit.
  - verify: gtests: a fog sphere gives counts within 3σ of the expected total; a half-zero grid has no
    points in the zero half; a voxel-independent run keeps points in unchanged regions identical after a
    density change elsewhere.
  - size: L

- [x] M743.P1.T3 — Volume relax and outputs
  - files: `Engine/Nodes/Geometry/GeoScatter.cpp`, `Tests/GeoScatter_Test.cpp`
  - approach: 3D relax with cube-root radii, points kept inside active voxels with positive field;
    outputs and attribute transfer per Scope.
  - verify: gtests: relaxed points stay inside the sphere; `density` output matches the sampled field.
  - size: M

**Verification gate:** release build, full ctest; audit addendum (volume parameters) in the PR body;
UAT collected at F48 - Scatter Toolkit.
- 2027-01-01 — Implemented in 6b0db673eb (milestone/m743-geoscatter-volumes): density = Density Scale × field (negatives 0) × Density Attribute over active voxels/tiles only; relax radius 0.561/cbrt(density); prim uvw in volumes is the voxel-space position; Voxels Independently turns off Force Total Count (Max Point Limit thins evenly); texture-space and projection-plane modes skip volumes; non-float volumes are skipped with a warning; Use Area For 2D Volumes defaults off (PM).
- 2027-01-01 — Screenshots accepted (user). Merged into the F48 branch with batch 2: PR #950 as e799184cd3 (gate 3 53176533507 + PR CI 53205660603 green).
