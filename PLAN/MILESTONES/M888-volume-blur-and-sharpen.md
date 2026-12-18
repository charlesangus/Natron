# M888 - Volume Blur And Sharpen

Size M. Deps: none.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds general `VolumeBlur` and `VolumeSharpen` geometry nodes for any VDB, built on sparse-tile filter kernels that M889 reuses inside the solver.

## Scope
**In:**
- `Engine/Geo/Sparse/SparseTileFilter.{h,cpp}` and `Engine/Gpu/Kernels/sparse_filter.{slang,cmake}`: separable box/gaussian blur, and unsharp sharpen with a threshold.
- Two VDB-group nodes with Group (grid-name pattern), Radius, Radius Units (Voxels/World), Iterations and a mask input.

**Out:**
- Solver-side sharpening (M889).

**Edge cases:**
- Level sets: blur is refused with a message. Use VDBSmoothSDF.
- Vector grids: filtered per component.
- An empty grid: passes through.

## Phase 888.1: Filters and nodes
- [ ] M888.P1.T1 — Sparse filter kernels
  - files: `Engine/Geo/Sparse/SparseTileFilter.{h,cpp}`, `Engine/Gpu/Kernels/sparse_filter.{slang,cmake}` (new), `Tests/Native/SparseTileFilter_Test.cpp` (new)
  - approach:
    - Blur over tiles using the 27-neighbour table (`SparseTileFieldGpu.h:122`). Sharpen is v + amount·(v − blur(v)), gated by the threshold.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - A delta blurs to the expected kernel weights.
    - A constant is unchanged by sharpen.
    - Results across a tile seam equal a dense reference.
    - GPU matches CPU.
  - size: M
- [ ] M888.P1.T2 — VolumeBlur and VolumeSharpen nodes
  - files: `Engine/Nodes/Geometry/VolumeBlur.{h,cpp,reg.inc}`, `VolumeSharpen.{h,cpp,reg.inc}` (new), docs, `Tests/Native/VolumeFilterNodes_Test.cpp` (new)
  - approach:
    - The pipeline is VDB → tiles (`SparseTileVDB`) → filter → VDB, keeping name, class and transform. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: VDB metadata is kept; values match the kernel test; a level set is refused with the message.
  - size: M

**Verification gate:** full ctest green including `SparseTileFilter_Test` and `VolumeFilterNodes_Test`.
