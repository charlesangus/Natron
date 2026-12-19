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
- [x] M888.P1.T1 — Sparse filter kernels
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
- [x] M888.P1.T2 — VolumeBlur and VolumeSharpen nodes
  - files: `Engine/Nodes/Geometry/VolumeBlur.{h,cpp,reg.inc}`, `VolumeSharpen.{h,cpp,reg.inc}` (new), docs, `Tests/Native/VolumeFilterNodes_Test.cpp` (new)
  - approach:
    - The pipeline is VDB → tiles (`SparseTileVDB`) → filter → VDB, keeping name, class and transform. Labels are the readable script names.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: VDB metadata is kept; values match the kernel test; a level set is refused with the message.
  - size: M

**Verification gate:** full ctest green including `SparseTileFilter_Test` and `VolumeFilterNodes_Test`.

## Decisions
- 2026-12-18 (PM): implementer's open points settled. Sharpen also refuses SDF grids (sharpening breaks a distance field as blur does). Blur grows the active region by radius × iterations; sharpen keeps the input's active tiles. A Filter Type knob (Box/Gaussian, default Gaussian) is added beyond the scope list. Amount may go negative (blurs instead), as documented. The nodes run on the CPU for now; the GPU kernels are exercised by the parity test and by M889 - Pyro Sharpen And Speed Limit Microsolvers inside the solver. The filter's sparse field also allocates velocity storage (unmeasured memory cost): a follow-up is filed to the inbox.
- 2026-12-18: P1 (T1+T2) committed as 6c369c2f3a on milestone/m888-volume-blur-and-sharpen; gate pending.
- 2026-12-19: gate 4 (run 50464495880, aa897a900e) green: full ctest (MoonRay deep flake passed on retry), f22_vdb_menu and node_icons_present PASS.
- 2026-12-19: Codex round 1 (5 findings) fixed; gate 5 green; PR CI 50473051921 green on re-run (two MoonRay debug flakes filed); merged into feature/f35-pyro via PR #725 (520aa0b089).
