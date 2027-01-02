# M744 - AttribInterpolate And PointsFromVolume

Third member of F48 - Scatter Toolkit. Two Houdini companions to Scatter: Attribute Interpolate (makes
scattered points stick to deforming geometry from prim num + prim uvw, or weights) and Points From
Volume (regular or tetrahedral point fills of a volume or closed mesh). Every control of each is ported.

Code (2026-12-03):
- `Engine/Nodes/Geometry/GeoInterpolate.{h,cpp}` (`geoBlendElement`, `geoCopyElement`).
- Kernel `primuv` evaluation: `Engine/Geo/GeoKernelBinding.cpp` (~172, ~852, F21 - Geometry Operators).
- VDB: `Engine/Geo/GeoVDB.h`, `GeoVDBConvert.*`, VDBFromPolygons node (F22 - Native VDB, landed);
  sampler from M743 - GeoScatter Volumes.
- Houdini: `.local/docs/houdini/nodes/sop/attribinterpolate.md`, `pointsfromvolume.md`.

## Scope

**In:**
- GeoAttribInterpolate: inputs Points and Source; modes Primitive Number and (u,v,w), Point Numbers and
  Weights, Vertex Numbers and Weights, Primitive Numbers and Weights; attribute name knobs and the
  attribute pattern to interpolate (P included); every Houdini parameter.
- GeoPointsFromVolume: Source Type, Construction Method (Dense Grid, Sparse Volume), Invert Volume, Point
  Configuration (Grid, Tetrahedral), Point Separation, Isovalue, Min Isovalue, Jitter Seed, Jitter Scale,
  Convert To Fog, Grid Offset, Add Scale Attribute, Particle Radius Scale, Dither Surface/Normal/Angle,
  Scatter Density, Relax Iterations, Oversampling, Oversampling Bandwidth, Create Output Group, Output
  Group. Closed polygon input is converted to an SDF first.

**Out:**
- ScatterAlign: M745 - GeoScatterAlign.

**Edge cases:**
- AttribInterpolate: a prim number out of range or a missing weights attribute leaves the point unchanged
  with a warning count.
- PointsFromVolume on an open mesh: node error, as Houdini.

## Phase 744.1: Attribute Interpolate

- [x] M744.P1.T1 — GeoAttribInterpolate node
  - files: `Engine/Nodes/Geometry/GeoAttribInterpolate.{h,cpp,reg.inc}` (new),
    `Engine/Nodes/Geometry/docs/GeoAttribInterpolate.md` (new), `Engine/CMakeLists.txt`,
    `Tests/GeoAttribInterpolate_Test.cpp` (new)
  - approach: per point, resolve source elements and weights by mode (prim + uvw → the prim's vertex
    weights, as GeoScatter's prim uvw output defines them; or explicit index/weight array attributes) and
    blend matching attributes with `geoBlendElement`.
  - verify: gtests: scatter a grid with prim num + prim uvw, deform the grid, interpolate P: every point
    lies on the deformed surface to 1e-6; each weights mode on a hand-built case.
  - size: M

## Phase 744.2: Points From Volume

- [x] M744.P2.T1 — GeoPointsFromVolume node
  - files: `Engine/Nodes/Geometry/GeoPointsFromVolume.{h,cpp,reg.inc}` (new),
    `Engine/Nodes/Geometry/docs/GeoPointsFromVolume.md` (new), `Engine/CMakeLists.txt`,
    `Tests/GeoPointsFromVolume_Test.cpp` (new)
  - approach: build an SDF/fog from the input (VDB pass-through or polygons via the VDBFromPolygons
    path), then fill: grid or tetrahedral lattice at Point Separation with offset and jitter, keep points
    inside the isovalue band (Invert flips), surface dithering, scale attribute, relax using GeoScatter's
    relax helper, output group.
  - verify: gtests: a unit cube with separation 0.1 gives ~1000 grid points all inside; tetrahedral
    configuration count matches the expected lattice; jitter seed changes positions, not count.
  - size: L

## Phase 744.3: Audit

- [x] M744.P3.T1 — Parameter audit for both nodes
  - files: report only (PR body); the two Houdini docs and the two node headers
  - approach: list every Houdini parameter and the matching knob with default; flag any gap.
  - verify: the tables cover every parameter heading in both docs.
  - size: S

**Verification gate:** release build, full ctest; audit tables in the PR body with no gaps; UAT collected
at F48 - Scatter Toolkit.
- 2027-01-02 — Implemented at 0dbff91b3c on milestone/m744-attribinterpolate-and-pointsfromvolume (syntax-checked; 25 gtests not yet built). No upstream reference dump exists for either node in `.local/tmp/meadow-dump` / `meadow-src`; only the `.local/docs` pages, which list no defaults, so the defaults in the audit are the implementer's choice and parity is unverified. "VDBFromPolygons" is `geoPolygonsToSdf`; Interpolate Groups is the Match Groups knob; Scatter Density reuses `scatterGeometry` relax. Isovalue can grow the shape only within the volume band (~1.5 separations), documented.
- 2027-01-02 — Review round 1 (Claude opus, PR #960): 19 fixed, 1 deferred — concave polygons with more than four corners can re-triangulate under deformation (the node sees only the deformed Source); documented, triangulate before scattering. Cooks now cancellable; per-primitive triangulation/arc cached. Fixes at 61dd99df6c.
- 2027-01-02 — Gate 3: node bug fixed (polygon-bounds lattice skipped the outer dither/oversampling band), float-position test tolerances; at b61eac67f8.
