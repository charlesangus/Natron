# M764 - Gate Timing Flakes

Two tests failed in ship gates of changes that did not touch their code, both on shared runners, both on timing. `ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails` (`Tests/Scene/ProgressiveRender_Test.cpp` ~2515) timed out in M257 - Cycles Deep Output's gate (run 47404683003): "the first session's remaking did not happen in 120 s", with restarts 1 and stallRemakes 0; it passed in the gate of M461 the same day. `GeoSpreadsheetOrderTest.CancellingMidSortReturnsPromptly` (`Tests/GeoSpreadsheet_Test.cpp` ~490) failed in the same milestone's gate (run 47456705386): the cancel returned in 103,998 microseconds against a 100,000 bound with no margin. This milestone finds why the first one timed out and fixes the cause (production or test), and restructures the second so that it proves promptness without a wall-clock bound a busy runner can miss. Origin: root inbox entries 2026-12-04 (natron-executor-5). Each test is its own phase.

## Scope

**In:**
- Reproduce and explain the MoonRay stall-remake timeout (`stallRemakes` stuck at 0 while the render process is stopped), under load, and fix the cause: a race in the stall detection in `Engine/Nodes/Scene/HydraRenderImpl.cpp` if there is one (the stall check ~6209-6226, `ProgressStall` ~259-312, the stall bounds ~175-205), or in the test's process stopper (`Tests/Scene/MoonRayTestProcesses.h`, `RenderProcessStopper` ~145-250) if the test is the cause.
- Restructure `CancellingMidSortReturnsPromptly` so that its assertion measures the work still done after the cancel (and, if time is kept, a margin generous enough for a loaded runner), keeping it able to fail on a real regression of the sort's cancel polling.

**Out:**
- The MoonRay progressive-frame work and the hdMoonray image counter (M725 - MoonRay Progressive Frame Count and its inbox follow-up).
- Changing the stall bounds' production defaults (30 s mid-render, 300 s startup) unless T1 shows a defect in them.
- Other timing tests: only these two.

**Edge cases:**
- The MoonRay test skips by early return when MoonRay is unavailable (`moonRayOrSkip()`); the repeat run must happen where MoonRay is installed (the dev container and the gate runner have it), and a skipped run must not be counted as proof.
- The sort test must still prove the sort stops: a regression that removes the polling in `Engine/Geo/GeoSpreadsheet.cpp` (the chunk loops with `kOrderChunk`, ~742-920) must fail it.
- A cancel that arrives after the sort finished is not a pass: the test cancels from inside the build (on a real condition) so that the sort is always still running.

**Assumptions:**
- Not yet established: why `stallRemakes` stayed 0 for 120 s. Candidates, to be settled by P1.T1: (a) the stopped process leaves `GetRenderStats` changing (a wall-clock-derived stat), so `ProgressStall::stalled()` keeps resetting its wait; (b) the stop lands before `_framed` is set, so the 120 s startup bound applies instead of the 3 s one (`RenderProcessStopper` triggers on `getMoonRayProgressReads()`, which counts only reads showing `percentDone > 0`, but `stalled()` is only called on passes where `!converged`); (c) the render pass blocks inside `renderGuarded` on the stopped process, so the stall check at ~6209 is never reached; (d) the `kRestartUnseen` (2 s) path drops the engine first and the status shows `unseenRemakes` instead.

## Phase 764.1: The MoonRay stall-remake test

- [x] M764.P1.T1 — Reproduce the timeout under load and name the cause
  - files: `Tests/Scene/ProgressiveRender_Test.cpp` (the test's failure text already prints `describeStatus()`, ~601), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (temporary trace only, not committed)
  - approach: in the natron-dev container run the test under CPU load (start `nproc` busy loops with `stress-ng` if present, otherwise `yes > /dev/null &` per core, in a separate shell) with `--gtest_filter=ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails --gtest_repeat=30`, until one iteration times out. On a failing iteration capture the status line (restarts, engines, unseenRemakes, stallRemakes, frames, samples) and, with a temporary trace in the render loop, per pass: `stalled()`'s `_framed`, the bound in force, whether `stats != _stats` each pass, and whether `renderGuarded` returned. Decide among candidates (a) to (d) and write the finding in the task's commit message. If it does not reproduce in 30 iterations at full load, widen to 100 and add a `taskset -c 0` run; if it still does not, report that and apply the defensive fixes of P1.T2 for (a) and (b), which the code reading supports.
  - verify: a written finding naming the cause with the trace line that shows it, or a recorded "not reproduced in N iterations" with the loads tried; no trace left in the tree (`git diff` is empty apart from the commit message).
  - size: L

- [x] M764.P1.T2 — Fix the cause and make the test wait on real conditions
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` and/or `Tests/Scene/MoonRayTestProcesses.h` and `Tests/Scene/ProgressiveRender_Test.cpp`, as T1 decides
  - approach: fix what T1 found. If it is the test: stop each process only once the render has observed the frame that the stall detection counts as framed (expose or reuse a count of reads that set `ProgressStall::_framed`, not just any read), and replace the fixed `NATRON_DELEGATE_STALL_S=3` race with a wait on `stallRemakes` that is bounded by the stall bound plus a generous margin rather than 120 s of silence. If it is production (a stat that moves while the process is stopped, or a blocked pass), fix the stall detection so a stopped process is detected within the bound regardless of load, and keep a stat that changes with real messages resetting the wait. Never add a backwards-compatible path. The test's second phase (the edit after the failure: `_render->invalidate()`, two more remakes) must wait on conditions the same way.
  - verify: `--gtest_filter=ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails --gtest_repeat=50` under the T1 load: `grep -c FAILED` of the output is 0 and the output holds 50 `OK` lines for this test (a skipped run prints no `OK` line from the body, so check the "MoonRay" availability line too); the other `ProgressiveRenderTest.*` tests still pass once.
  - size: L

**Verification gate:** build + the `ProgressiveRenderTest` suite green, the stall test repeated 50 times under parallel load with no `FAILED`; PR CI green.

## Phase 764.2: The spreadsheet cancel test

- [x] M764.P2.T1 — Measure work after the cancel instead of a 100 ms wall-clock bound
  - files: `Tests/GeoSpreadsheet_Test.cpp` (`GeoSpreadsheetOrderTest.CancellingMidSortReturnsPromptly` ~490-505, the `FakeSource` helper it uses)
  - approach: replace the 150 ms sleeping canceller with one that fires from inside the build: have the `FakeSource` key function (called by the sort's key-reading phase) count calls in an atomic and set `cancelled` when the count first reaches a fixed number (for example 5% of `kRows`), recording the call count at that moment in a second atomic. After `geoSpreadsheetBuildOrder` returns, assert (1) the result is null, (2) the number of key reads after the cancel is below a bound derived from the polling granularity: threads times `kOrderChunk` times a small factor (read `kOrderChunk` and the thread count from `Engine/Geo/GeoSpreadsheet.cpp`, ~742-920; expose the constant to the test through the existing internal header if it is not already visible), far below the remaining `kRows`, and (3) as a coarse sanity bound only, that the call returned in under 5 seconds. If the sort has a phase that does no key reads (the `std::sort` of chunks), add a second cancel point from the chunk comparison counter or, if that cannot be hooked without changing production code, keep a time bound measured against an uncancelled run of the same input on the same machine (cancelled latency must be below a quarter of the uncancelled duration measured in the same test) rather than an absolute one. Do not change production code.
  - verify: `ctest -R GeoSpreadsheetOrderTest` passes; `--gtest_filter=GeoSpreadsheetOrderTest.CancellingMidSortReturnsPromptly --gtest_repeat=100` run while `nproc` busy loops are active gives no `FAILED` in the output; temporarily removing the cancel polling in the key-reading chunk loop (~line 842 in `GeoSpreadsheet.cpp`'s order build, local edit only, reverted) makes the test fail, which proves it still guards the regression.
  - size: M

**Verification gate:** build + `ctest -R "GeoSpreadsheet"` green; the repeat run above shows no `FAILED`; PR CI green.

## Decisions
- 2026-12-06 (natron-executor-1): PR CI for this PR failed on a new flake from main. `WarpChainAbortLatencyTest`, merged with M765, hit ctest's 300 s limit in the debug build under parallel ctest; it passed at 162 s on the serial rerun. It fits this milestone's goal and would otherwise fail every PR, so it is fixed here: the timer-based latency tests are made fast in debug without weakening their bounds.
