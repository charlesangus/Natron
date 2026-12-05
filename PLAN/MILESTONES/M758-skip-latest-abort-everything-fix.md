# M758 - Skip-Latest Abort-Everything Fix

On a `GenericSchedulerThread` whose `tasksQueueBehaviour()` is `eTaskQueueBehaviorSkipToMostRecent`, an abort-everything cancel (`abortThreadedTaskIfWorking(keepOldestRender = false, abortQueuedTask = true)`) sent while a task A is running only adds to the abort count. A task B queued before the cancel survives the Aborted reset (that reset clears `enqueuedTasks` only for `eTaskQueueBehaviorProcessInOrder`), and if nothing is queued after it, B runs in full although the caller was told its work was cancelled. M712 - Scheduler Idle Abort Hand-Back fixed the same hole for the idle window by marking the next task `_abortedBeforeTaken`; this milestone applies the same marking in the Aborted reset for skip-to-most-recent schedulers, with a stop-window test. Origin: inbox entry 2026-12-03T05:00 (refs M703 - Writer Cancel Before Start and M712), found in M712's review round 1.

## Scope

**In:**
- In `GenericSchedulerThread::run()`'s reset section (`Engine/GenericSchedulerThread.cpp` ~777-800), when the state is `eThreadStateAborted`, the behaviour is skip-to-most-recent and `abortOfQueuedTaskRequested` was set by an abort-everything request, mark the task the thread takes next with `_abortedBeforeTaken`, so that it reaches its stop and is aborted instead of running whole.
- The task taken next is `enqueuedTasks.back()` after the post-abort queue has been spliced in: a task queued after the cancel (it sits in `queuedTaskWhileProcessingAbort`) is the newer work and must run unaborted; B is marked only when nothing was queued after the cancel.
- A stop-window test in `Tests/SchedulerAbortLatency_Test.cpp` using the existing `QueuedAbortScheduler` and stop-window hook.

**Out:**
- In-order schedulers: the Aborted reset already clears `enqueuedTasks` for them (~780).
- A plain cancel (`abortQueuedTask` false, or `keepOldestRender` true): never marks a queued task, as today.
- Changing abort latency or the idle-window handling M712 added (the block at ~790-797 stays).

**Edge cases:**
- Cancel while A runs, B queued before it, nothing after: B is marked and aborted (the bug).
- Cancel while A runs, B queued before it, C queued after: C runs unaborted, B is dropped by skip-to-most-recent as superseded and is not marked (marking it is harmless, but only the task taken next may carry the flag).
- Cancel while A runs, nothing queued: no mark, the thread goes idle.
- Two abort-everything cancels in one window: one mark.
- A marked task that is taken must clear its flag (the take path at ~687-695 already does) so that it does not carry to the next task.
- A quit in the same window: `onQueuedTasksDropped()` still gets the queued tasks (unchanged).

**Assumptions:**
- `abortOfQueuedTaskRequested` is set in `abortThreadedTaskIfWorking` (~483-485) only for `abortQueuedTask && !keepOldestRender` while the thread is working, which is exactly the abort-everything-while-running case, and it is reset under `abortRequestedMutex` at the end of the reset section (~803).

## Phase 758.1: Mark the queued task in the Aborted reset

- [x] M758.P1.T1 — Mark the next task for an abort-everything on a skip-to-most-recent scheduler, with a stop-window test
  - files: `Engine/GenericSchedulerThread.cpp` (reset section in `GenericSchedulerThread::run()`, ~777-805, next to the idle-window marking block), `Tests/SchedulerAbortLatency_Test.cpp` (new tests beside `AnAbortOfEverythingAsASkippingThreadGoesIdleAbortsTheTaskQueuedBefore` ~1763-1770 and the `expectAnAbortOfEverythingAsTheThreadGoesIdleToAbortTheTaskQueuedBefore` helper)
  - approach: in the reset section, after the `if (state == eThreadStateAborted)` block and before `_imp->enqueuedTasks.splice(... queuedTaskWhileProcessingAbort)`, add: when `state == eThreadStateAborted`, `behavior == eTaskQueueBehaviorSkipToMostRecent`, `_imp->abortOfQueuedTaskRequested`, `_imp->queuedTaskWhileProcessingAbort.empty()` and `!_imp->enqueuedTasks.empty()`, set `_abortedBeforeTaken = true` on `_imp->enqueuedTasks.back()` if it is not null. Reuse the existing condition's shape rather than duplicating it: factor the shared marking into a small local lambda used by both this case and the idle one. Do not change the in-order path. Tests, using the existing `QueuedAbortScheduler`/`NumberedTask` helpers and `setStopWindowHookForTesting`: (a) skip-to-most-recent, task A running and held at a stop-window point, B queued, abort-everything sent, A released: B is aborted (does not run its body; its stop path runs) and no later task is affected; (b) the same with C queued after the cancel: C runs whole and B does not run; (c) a plain cancel (keepOldestRender true, abortQueuedTask false) in the same setup leaves B to run (guards over-marking); (d) the in-order scheduler in the same setup is unchanged. Tests wait on stop-window points and task completion flags with a bounded `wait_for`, not on sleeps.
  - verify: `ctest -R SchedulerAbortLatency` (the new tests plus the existing 40-odd) passes; the (a) test fails on a build without the `.cpp` change (revert it locally to confirm) and passes with it; run `--gtest_filter='SchedulerAbortLatencyStopWindow.*' --gtest_repeat=50` and grep the output for `FAILED`, never counting `PASSED`.
  - size: M

**Verification gate:** build + `ctest -R "SchedulerAbortLatency|GenericSchedulerAbortWait|RenderSchedulerAbort"` green, with the new stop-window tests repeated 50 times and no `FAILED`; PR CI green.
