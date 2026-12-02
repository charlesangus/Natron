# M698 - Writer Abort Atomicity

`RenderEngine::abortRenderingInternal` (`Engine/OutputSchedulerThread.cpp` ~3091) calls `scheduler->isWorking()` and then `abortThreadedTask()`. If the scheduler thread takes a queued task between those two calls, the abort sees Idle and that task renders unaborted. M697 - Render Test Determinism closed the same window in `GenericSchedulerThread::run()`/`quitThread()` and added `dropPendingTasks(bool* working)` and the stop-window test hooks (`setStopWindowHookForTesting`, `StopWindowPointEnum`). The non-viewer abort path was left alone because closing it with `dropPendingTasks(&working)` would also drop renders queued behind a failed or aborted render on the same writer (M697 review round 1; inbox 2026-12-01T19:00).

## Scope

**In:**
- Decide what an abort on a writer means for renders queued behind the aborted one (render queue, failure path), from the callers and the render-queue design.
- Make the check-and-abort atomic, so a task taken in the window is aborted.
- A test that drives a take into the window through the M697 hooks and fails without the fix.

**Out:**
- The viewer abort path (`ViewerInstance`), already covered by M697.
- Changing the render queue's retry or failure policy beyond what the abort needs.

**Edge cases:**
- **An abort with tasks queued behind the running one:** follows the decision in T1; the test asserts it.
- **An abort while idle with an empty queue:** no-op, no wait.

## Phase 698.1: Fix

- [ ] M698.P1.T1 — Decide the queued-render behaviour and make the abort atomic
  - files: `Engine/OutputSchedulerThread.{h,cpp}` (`abortRenderingInternal` ~3091 and its callers), `Engine/GenericSchedulerThread.{h,cpp}` (`dropPendingTasks`, `abortThreadedTask`, the stop-window hooks), the render queue callers (`grep -rn abortRendering Engine Gui`)
  - approach: Read every caller of the writer abort and the render-queue code to see whether renders queued behind an aborted one must survive. If they must, add a scheduler call that, in one `enqueuedTasksMutex` section, reads the state and marks the running or just-taken task aborted without dropping the queue; otherwise use `dropPendingTasks(&working)`. Record the decision in this file's Decisions.
  - verify: a new test in `Tests/SchedulerAbortLatency_Test.cpp` (or beside it) holds the scheduler thread at the take point with the M697 hook, aborts, releases it, and asserts that the taken task saw the abort and that queued tasks behave per the decision; it fails with the old two-call sequence. `ctest -R SchedulerAbortLatency --repeat until-fail:50 -j4` passes.
  - size: M

## Decisions
