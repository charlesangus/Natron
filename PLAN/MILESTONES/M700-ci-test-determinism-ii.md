# M700 - CI Test Determinism II

Two test-only flakes keep failing PR CI on unrelated lanes and cost a re-run each time (M672 - Null-Safe Knob Keyframe Setter failed twice in a row on them, 2026-12-02). Follows M697 - Render Test Determinism.

1. **`USDRenderNodeTest.ASettingsScopeWithAFileIsEvaluatedOncePerFrame`** (`Tests/Scene/USDRender_Test.cpp` ~1102) counts one evaluation too many (34 vs 33, 37 vs 36), with the "meters per unit is 0.01" message in the log. M697 fixed its camera-only sibling with a scene-worker settle (`SceneWorker::waitAllIdle`) before the baseline and before the check; this one and any other settings-summary counting test in the file never got it.
2. **ctest `NatronUtilityRaster`** (26 tests in one ctest entry) hits the 300 s timeout in PR CI's debug Test leg. The watchdog stack (run 46801361309 attempt 1) shows llvmpipe compiling a compute pipeline (`lvp_CreateComputePipelines` → `nir_opt_loop_unroll`) from `gpu::GpuKernel::createPipeline` via `WavefrontGpu` in `expectUntracedMatchesTraced`; single tests take 20–42 s. It is slow, not hung.

## Scope

**In:**
- The settle from M697 in every counting test of `USDRender_Test.cpp` that reads a settings-summary or evaluation count.
- Splitting the `NatronUtilityRaster` ctest entry so no entry runs anywhere near 300 s on a CI runner (the suite already has Passes/Support/Fallback siblings; follow how they are registered). Sharing a pipeline cache across the suite's `WavefrontGpu` instances is welcome if it is a small, test-side change.

**Out:**
- Raising any ctest TIMEOUT.
- `NatronUtilityCancelLatency` (a product stop-latency issue, inbox 2026-12-02T01:30).
- Any product code change.

## Phase 700.1: Fix

- [x] M700.P1.T1 — Settle every USDRender counting test and split the NatronUtilityRaster ctest entry
  - files: `Tests/Scene/USDRender_Test.cpp` (the M697 settle on the camera-only test ~1037 is the model), `Tests/Scene/NatronUtilityRaster_Test.cpp`, the ctest registration for `NatronUtilityRaster*` (`grep -rn NatronUtilityRaster Tests/CMakeLists.txt Tests/*.cmake Tests/Scene`)
  - approach: In `USDRender_Test.cpp`, find every test that compares an evaluation or settings-summary count and add the same settle before the baseline and before the check. For the raster suite, split the single `NatronUtilityRaster` ctest entry into several entries by gtest filter (about 6–8 tests each, the untraced-vs-traced tests spread across them), registered the same way as `NatronUtilityRasterPasses`/`Support`/`Fallback`, so every test still runs exactly once.
  - verify: `ctest -R 'USDRenderNodeTest' --repeat until-fail:20 -j4` passes; `ctest -N -R NatronUtilityRaster` lists the new entries and the union of their filters covers all 26 tests (compare `--gtest_list_tests`); each new entry runs well under 300 s in the gate's ctest log.
  - size: M

## Decisions
- 2026-12-02 (PM) — Merged as PR #479 (c05b14ff95) after two green PR CI attempts on run 46859167773.
