# M889 - Pyro Sharpen And Speed Limit Microsolvers

Size M. Deps: M884, M888.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-12-18-f35-uat-round-1-redesign.md` (supersedes parts of `2026-11-22-vdb-pyro-solver.md`); design calls and full breakdown: `PLAN/DESIGN/2026-12-18-f35-pyro-redesign.md`.

Adds two microsolvers:
- `PyroSharpen`: Fields default `density vel`, plus Cd with its own threshold. It fixes the missing density/velocity sharpening (diagnosis §5).
- `PyroSpeedLimit`: new.

## Scope
**In:**
- Sharpen: Fields, Amount (rate per second), Radius, Threshold and Control Field. It takes over round-1 Cd sharpening (`PyroFields.h` `sharpening`, `sharpenRadius`, `sharpenThreshold`).
- Speed Limit: Max Speed, Mode (Clamp / Soft) and Control Field.

**Out:**
- Viscosity, which stays in PyroSolver (design call 11).

**Edge cases:**
- Sharpening `vel` runs per face component on the staggered lattice.
- Threshold 0 sharpens everywhere.
- Speed limit on faces: limits the face component by the interpolated centre speed, so it is never above the limit after the step.

## Phase 889.1: Nodes
- [ ] M889.P1.T1 — PyroSharpen
  - files: `Engine/Geo/Pyro/PyroSharpen.{h,cpp}` (new, using `SparseTileFilter`), `Engine/Nodes/Pyro/PyroSharpen.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroLimitNodes_Test.cpp` (new)
  - approach:
    - Per substep: v += rate·dt·(v − blur(v)). The GPU path uses M888 kernels with `flush()` between the blur and the apply.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify:
    - Density edge contrast after 12 frames is higher than without.
    - The `vel` path runs on faces.
    - Cd equals round-1 `pyroFilterColor` sharpening.
    - GPU matches CPU.
  - size: M
- [ ] M889.P1.T2 — PyroSpeedLimit
  - files: `Engine/Geo/Pyro/PyroLimit.{h,cpp}`, `Engine/Gpu/Kernels/pyro_limit.{slang,cmake}` (new), `PyroSpeedLimit.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroLimitNodes_Test.cpp`
  - approach:
    - A pointwise clamp or soft limit.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the maximum centre speed is ≤ the limit after the step; with the limit above the maximum, the result is bit-identical; GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroLimitNodes_Test` on CPU and lavapipe.
