# M697 - Render Test Determinism

Four tests depend on timing or on stray background work, and fail on loaded CI runners. None of them is related to the diffs they failed on:

1. **`NatronUtilityRaster.PassesBatchedIntoOneSubmissionDrawWhatPassesWaitedForDraw`** (`Tests/Scene/NatronUtilityRaster_Test.cpp:2080`, from M514 - Utility Raster Mode). `executor.batchesJoined()` stayed at 5 instead of increasing, under the `interactive` trace. Seen in M414 - Geometry Advanced Modeling's PR CI, run 46647441837, where the same job's watchdog showed a 225 s llvmpipe pipeline compile. Passes only join a batch if they arrive while one is open.
2. **`USDRenderNodeTest.ACameraOnlyEditFindsTheSettingsSummaryWithoutEvaluatingTheScene`** (`Tests/Scene/USDRender_Test.cpp:1037-1038`). `settingsSummaryEvaluationCount()` was 28 against 27 expected, and `settingsSummaryReadCount()` was 19 against 18. Seen in M416 - Geometry Deformers And Time's PR CI, run 46656182588; it also failed on ctest's rerun in that job. Some stray evaluation lands between the baseline and the check.
3. **`NatronUtilityCancelLatency`** misses its cancel-latency bound on a loaded runner.
4. **`SchedulerAbortLatency`**: M514 fixed the larger race. A small window is left in `GenericSchedulerThread::run()` between taking a queued task and marking the thread active, so a stop arriving in that window sees "not working" and is missed.

## Scope

**In:**
- The four tests above.
- The product fixes their diagnoses call for.

**Out:**
- Hydra engine-construction crashes, owned by M696 - Cycles Engine Construction Race.
- Raising timeouts or bounds as the fix. A bound may change only when the diagnosis shows the work really takes that long on a loaded runner.
- Retries.

**Edge cases:**
- **A real product bug behind a flake:** fix it in the product, with a test that fails without the fix.

## Phase 697.1: Fix

- [x] M697.P1.T1 — Make the raster batching join deterministic
  - files: `Tests/Scene/NatronUtilityRaster_Test.cpp` (~2040–2090); the batch executor in the Utility raster code (find it from `batchesJoined`)
  - approach: hold the batch open with a test hook until the waiting passes are queued, then release it. Assert on the join, never on timing.
  - verify: `ctest -R NatronUtilityRaster --repeat until-fail:20 -j8` passes under CPU load
  - size: M
- [x] M697.P1.T2 — Find and remove the stray settings-summary evaluation
  - files: `Tests/Scene/USDRender_Test.cpp` (~1000–1040), `Engine/Nodes/Scene/USDRender*.cpp` (the settings-summary counters)
  - approach:
    - Find which call produces the extra evaluation and read: a scene-worker job, a background hash refresh, or a previous test's late work.
    - If the product does redundant work, fix the product.
    - Otherwise wait for the node to be idle before taking the baseline.
  - verify: `ctest -R USDRenderNodeTest --repeat until-fail:20 -j8` passes under load
  - size: M
- [x] M697.P1.T3 — Make NatronUtilityCancelLatency measure cancel latency, not load
  - files: the NatronUtilityCancelLatency test (find it with grep), and the cancel check it measures
  - approach: measure from the cancel to the renderer's next cancel check or exit, using timestamps the renderer records, instead of wall time that includes scheduling delay. Keep a bound that still catches a renderer that stops checking.
  - verify: passes 20 of 20 under load, and still fails when a cancel check is disabled by hand
  - size: M
- [x] M697.P1.T4 — Close GenericSchedulerThread's start window
  - files: `Engine/GenericSchedulerThread.cpp` (`run()`), the SchedulerAbortLatency test
  - approach: mark the thread active under `enqueuedTasksMutex` in the same critical section that takes the task, so a stop either sees it working or finds the queue empty. Add a test that drives a stop into that window with a test hook.
  - verify: `ctest -R SchedulerAbortLatency --repeat until-fail:50 -j8` passes under load, and the new test passes
  - size: M

**Verification gate:**
- Full build and ctest green.
- Each task's repeat command passes under load.
- Two consecutive PR CI runs of this branch with no retries.

## Decisions

- 2026-12-01 (PM) — Review round 1 on PR #455: 4 major and 3 nit findings, all addressed in ad5d0c332f.
  - The stop-window tests now drive the race from the stopper's side.
  - `quitThread` swaps the queue and reads the state in one locked section.
  - Added a learned-pass-time check, a stop latency of -1 when nothing was measured, one settle deadline, and the `ForTesting` rename.
  - **Declined:** the fixer's change to `RenderEngine::abortRenderingInternal` for non-viewers. It dropped renders queued behind a failed or aborted render on the same writer, which is a product behaviour change outside this milestone. The narrower race there (abort reads Idle while the thread takes a queued task) is filed in the inbox.
- 2026-12-01 (PM) — Merged as #455 (4384b5a1b9) after two consecutive green PR CI runs (46724849103 attempts 1 and 2). Round-1 gate: debug ctest green, SchedulerAbortLatencyStopWindow 50/50 in parallel.
