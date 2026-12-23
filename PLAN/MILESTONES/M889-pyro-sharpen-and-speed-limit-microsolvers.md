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
- [x] M889.P1.T1 — PyroSharpen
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
- [x] M889.P1.T2 — PyroSpeedLimit
  - files: `Engine/Geo/Pyro/PyroLimit.{h,cpp}`, `Engine/Gpu/Kernels/pyro_limit.{slang,cmake}` (new), `PyroSpeedLimit.{h,cpp,reg.inc}` (new), docs, `Tests/Native/PyroLimitNodes_Test.cpp`
  - approach:
    - A pointwise clamp or soft limit.
    - Old gtest: `INSTANTIATE_TEST_CASE_P` only; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`.
  - verify: the maximum centre speed is ≤ the limit after the step; with the limit above the maximum, the result is bit-identical; GPU matches CPU.
  - size: M

**Verification gate:** full ctest green including `PyroLimitNodes_Test` on CPU and lavapipe.

## Decisions
- 2026-12-22 — P1.T1+T2 (93a405cee7, unbuilt). Departures: Cd sharpening uses the SparseTileFilter gaussian (variance radius²) instead of round 1's mirrored 6-neighbour diffusion, so Cd is compared with a round-1 copy at 5% relative error, not equality; the solver no longer sharpened Cd itself. Amount defaults to 1 (Cd is not in the default Fields `density vel`). A separate Color Threshold knob carries round 1's colour-length threshold. New `pyro_sharpen_apply` kernel (the existing one cannot scale by a control field); the blurred copy is held to the end of the substep instead of a flush (a flush would free it). Speed limit: centre speed overestimated from absolute face averages, each face takes the stronger slowdown of its two voxels; Max Speed defaults to 5; Soft mode leaves speeds up to half the limit untouched.
- 2026-12-23 — Gate 1 (51177802918) failed only `PyroSharpen.AControlFieldAtZeroLeavesTheFieldsAlone`: a bitwise compare saw -0 become +0 under a zero weight; the test now compares values (430bf6d21d). Gate 2 (51195590373) green 1573/1573. Draft PR #768; review round 1 (Claude).
- 2026-12-23 — Review round 1 (Claude, PR #768; 3 medium, 5 low): 7 fixed in 809b69eded, 1 deferred to M985 - Shared Pyro Control Remap Helpers. Speed limit: edge centres keep at or below Max Speed with a non-zero background; a background faster than Max Speed (Soft) or twice it (Clamp) cannot be fixed by scaling, so that centre's own faces are zeroed (documented). Sharpen reuses one blurred buffer and one ping-pong pair sized for the largest field (new `sparseTileBlurGpu` overload taking caller buffers). Gate 3 running.
- 2026-12-23: PR CI 51251690194 green after rerun of the MoonRay abort flake (filed); squash-merged into feature/f35-pyro as 527be6142c.
