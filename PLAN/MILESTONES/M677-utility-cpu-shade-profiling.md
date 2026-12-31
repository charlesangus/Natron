# M677 - Utility CPU Shade Profiling

The Nucleon Utility CPU path is slow in debug builds: the M650 - Delegate Preview Surface Refraction refraction test renders 32×32 at 64 samples (ray depth 4, refraction depth 4) and takes ~60-75 s per render in the debug PR CI build, ~1 ms per sample path, with the watchdog showing the time in the wavefront workers' `utilityShadeSurface`. M650 split its tests into one suite each as a stopgap. Profile it and make the CPU shade path cheaper where the profile justifies it.

Code:
- `utilityShadeSurface`: `Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang` ~434, CPU call sites `Engine/Nodes/Scene/Utility/UtilityKernels.cpp` ~122/~258.
- Wavefront loop: `Engine/Nodes/Scene/Utility/WavefrontCpu.cpp` (pass loop ~128, bounce loop ~320).
- The test: `Tests/Scene/USDRenderPreviewRefraction_Test.cpp` (Utility suite, from M650).

## Scope

**In:**
- A profile of the CPU Utility render in debug and release builds.
- The fixes the profile justifies.

**Out:**
- GPU Utility performance.
- Re-merging M650's split test suites (they can stay split).

**Assumptions:**
- The release build is much faster and the cost is debug-specific (asserts or unoptimised code in hot loops); the profile confirms or refutes this.

## Phase 677.1: Profile

- [ ] M677.P1.T1 — Profile the Utility refraction render on the CPU
  - files: Decisions section of this file (report only); tools/bench scripts if a small driver is needed
  - approach: In natron-dev, run the Utility refraction test in the debug and release builds and sample stacks (no perf in the container: eu-stack with `-u root --privileged`, or `tools/bench/node_profile.sh`). Attribute time to shading, BVH traversal, sampling, allocation and asserts; look for per-sample heap allocations, debug asserts or bounds checks in the per-sample loops, and redundant work per bounce. Record a table (debug and release ms/sample path, top 10 frames) and a ranked list of proposed fixes with expected gain.
  - verify: the table and fix list are in `## Decisions`.
  - size: M

## Phase 677.2: Fix

- [ ] M677.P2.T1 — Apply the profiled fixes to the CPU shade path
  - files: Engine/Nodes/Scene/Utility/UtilityKernels.cpp, Engine/Nodes/Scene/Utility/WavefrontCpu.cpp, Engine/Nodes/Scene/Utility/Kernels/ShadeSurface.slang (only where the CPU path is affected)
  - approach: Implement the fixes from P1.T1's list that each give at least 10% on the debug test, typically hoisting allocations out of per-sample loops and moving debug-only checks out of the hot path. Rendered output must not change.
  - verify: the Utility refraction test's debug time drops by the amount P1.T1 predicted (recorded); existing Utility goldens pass unchanged.
  - size: L

**Verification gate:** the Utility refraction test runs at least 3× faster in the debug build than before (both times recorded in `## Decisions`); all Utility render tests and goldens pass in ctest; PR CI green.

## Decisions

- 2026-11-30 — Filed from the inbox (seen in M650 PR CI).
- 2026-12-31 — Profiling approach (natron-executor-4): no local stack sampling, since the 4-core host is shared and natron-dev is single-tenant. Baseline and after timings come from remote debug ctest (`build.sh debug --tests --ctest-regex USDRenderUtilityPreview`, baseline run 53011994189). Attribution is from a code read by an opus consultant.
