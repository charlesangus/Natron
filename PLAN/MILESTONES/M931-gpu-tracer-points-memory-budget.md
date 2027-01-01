# M931 - GPU Tracer Points Memory Budget

Deferred review finding (low) from M852 - Utility Renderer Points (PR #654, comment 4868025326), filed 2026-12-14.

The GPU tracer's `entry.points` (a host copy of each point's centre and radius, duplicating the shade table's rows) is not counted in the GPU memory budget checked in `GpuTracer::updateScene`. This milestone counts it, for kept and new points entries, so the budget covers every copy of the point data the tracer holds. `entry.boxes` staging is already released after the build.

## Scope

**In:**
- Counting `entry.points` in the budget, or removing it by reading the shade table.
- A test that a scene near the budget is accepted or refused consistently with the real footprint.

**Out:**
- Changing the `entry.boxes` staging: already released after the build.

## Phase 931.1: Count the points copy

- [x] M931.P1.T1 — Count every points entry's `points` buffer in `updateScene`'s memory budget (b271d22ca3)
  - files: Engine/Nodes/Scene/Utility/GpuTracer.cpp, Engine/Nodes/Scene/Utility/GpuTracer.h
  - approach: Pull the row arithmetic in `stagePoints` (`rows = steps * drawn + (drawn + 3) / 4`, times `4 * sizeof(float)`, GpuTracer.cpp:1396-1399) into one file-local helper `pointsBufferBytes(drawn, steps)`, and use it both there and in the budget block (GpuTracer.cpp:2255-2285). For a kept entry that `matches()`, add the size of its `points` buffer next to `structureBytes()`. For an entry about to be staged, count its drawn points with `UtilityScene::pointDrawn` (the same test `stagePoints` uses) at `deformSteps(source, snapshot)` steps, so the estimate equals what `stagePoints` will allocate. Add a test accessor `std::uint64_t budgetedBytes() const` beside `instanceStructureCount()` in GpuTracer.h: the `structureBytes + scratchBytes` total the last update compared, or 0 when it compared none. Change the OutOfMemory message's "acceleration structures" to "acceleration structures and points" and keep the "<n>-byte memory budget" wording that the existing test matches. Add no size caps on user data; only the VRAM budget refuses.
  - verify: `tools/ci/local/syntax-check.py --root <wt> Engine/Nodes/Scene/Utility/GpuTracer.cpp`; read the diff to confirm `stagePoints` and the budget call the same helper; the existing `AScenePastTheMemoryBudgetRunsOutOfMemory` still compiles unchanged.
  - size: M
- [x] M931.P1.T2 — Test that a points scene at the budget is accepted and one byte under it is refused (b271d22ca3; see Decisions)
  - files: Tests/Scene/NatronUtilityTracer_Test.cpp
  - approach: Add a `TEST_P(NatronUtilityTracer, ...)` inside the existing `#ifdef NATRON_HAVE_GPU` block, next to the budget test at line 1386. Return early when `makeUncheckedGpuTracer()` gives null, the same way that test does. Old bundled gtest: no `GTEST_SKIP`, and keep `INSTANTIATE_TEST_CASE_P`. Build a points geometry with `setPointTopology` (as `addUnitPoint` does at NatronUtilityPoints_Test.cpp:618-626), with about 1000 points, a few of them zero-radius (undrawn). Call `setPointMode(Tracer::PointShape::Sphere, false)`. On a fresh tracer with a `1 << 40` budget, update and read B = `budgetedBytes()`. Then check: a fresh tracer limited to B accepts; a fresh tracer limited to B - 1 fails with `Status::OutOfMemory`; and B exceeds the structure-only total by exactly the points buffer bytes (drawn × 16 + index rows), computed in the test from the scene. Finally, on the first tracer, add an instance and update again; B must still include the kept entry's points bytes.
  - verify: the new test and `AScenePastTheMemoryBudgetRunsOutOfMemory` pass under the GPU backend in the remote gate; `syntax-check.py` on the test file passes locally.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` green, including NatronUtilityTracer* and NatronUtilityPoints*, then PR CI green on the head commit.

## Decisions

- 2026-12-31 — Elaborated at claim (natron-executor-4, opus consultant). `entry.points` is counted in the budget rather than replaced by reads of the shade table, for four reasons. The shade table reaches the device only after `tracer.update` (WavefrontGpu.cpp:4675/4714/4724), and `GpuTracer` has no handle on it and runs without it in tests. Its layout keeps undrawn points and has no drawn-index rows (Wavefront.cpp:1232-1234 vs GpuTracer.cpp:1376-1429). Kept `PointsEntry`s outlive shade-table re-uploads (GpuTracer.cpp:2273-2276), so stored addresses could dangle. Counting is one helper and two additions. The copy is mapped, host-preferring staging memory; on integrated GPUs that is the device-local heap the budget measures.
- 2026-12-31 — P1.T2 deviation: no API exposes the structure-only total, and driver structure sizes can't be computed in a test. So the test checks the accept-at-B / refuse-at-B−1 boundary and B > the points bytes, not exact equality with structures + points.

- 2026-12-31 — Merged into feature/f57-utility-renderer-batch as 53bd0d3122 (PR #933). Gate: release targeted NatronUtilityTracer|NatronUtilityPoints 17/17 (run 53064870124); full release gate 1909/1910 earlier, the one failure the test miscount since fixed. Review round 1 (Claude opus): 1 medium, 4 low; 4 fixed, finding 2 (uninstanced resident data, rebuild peak) deferred to M1208 - GPU Tracer Mesh Buffers Memory Budget. No second round: the fixes were test-side plus a bounded stop poll.
