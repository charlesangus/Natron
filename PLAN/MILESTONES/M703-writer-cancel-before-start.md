# M703 - Writer Cancel Before Start

A writer cancel (progress panel, node abort) that lands after `GenericSchedulerThread::startTask` queues a render but before the scheduler thread takes it doesn't abort that render: `abortThreadedTaskIfWorking` (added by M698 - Writer Abort Atomicity) sees the thread idle, and the render then runs in full. Inbox 2026-12-02T00:30, left out of M698's scope.

## Scope

**In:**
- An abort marks the head task that is queued but not yet taken, so it never starts (or starts already aborted and ends at once through the normal stop path).
- Renders queued behind it by the writer's own queue still run: they advance through `notifyRenderFinished` from `DefaultScheduler::onRenderStopped`, so the aborted head must still reach the stop path that advances the queue (see M698's Decisions — dropping a task without `stopRender` stalls the writer's queue, `BlockingBackgroundRender` and the app render queue).
- A test using the M697/M698 stop-window hooks (`setStopWindowHookForTesting`, `StopWindowPointEnum`) that queues a task, aborts before the thread takes it, and asserts the task never renders a frame while a task queued behind it still runs.

**Out:**
- The viewer abort path (`ViewerInstance`).
- Render-queue retry/failure policy.

## Phase 703.1: Fix

- [x] M703.P1.T1 — Abort a queued-but-untaken head task without stalling the writer's queue
  - files: `Engine/GenericSchedulerThread.{h,cpp}` (`startTask`, `abortThreadedTaskIfWorking`, `dropPendingTasks`, the take point in `run()`/`threadLoopOnce`, the stop-window hooks), `Engine/OutputSchedulerThread.{h,cpp}` (`abortRenderingInternal`, `onRenderStopped`, `notifyRenderFinished`), `Tests/SchedulerAbortLatency_Test.cpp` (M698's test is the model)
  - approach: Under the same `enqueuedTasksMutex` section M698 uses, when the thread is idle but a task is queued, flag that task as aborted so the thread, on taking it, goes straight to the normal stop/finished path (no frames rendered) — never silently drop it. Record in Decisions how the aborted head reaches `notifyRenderFinished`.
  - verify: new test(s) in `Tests/SchedulerAbortLatency_Test.cpp`: abort between `startTask` and the take → the task renders no frame and its stop path runs; a second task queued behind it still runs to completion. Fails without the fix. `ctest -R SchedulerAbortLatency --repeat until-fail:50 -j4` passes.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer) — An abort that finds the writer's scheduler idle with a render queued marks that render (a per-task flag, turned into the per-run abort counter when the render is taken), so it runs aborted straight through `stopRender` → `onRenderStopped` → `notifyRenderFinished` and the writer's queue still advances; viewers opt out (`abortQueuedTask = !isViewer`). Known edge: `waitForAbortToComplete` after such an abort returns at once (the thread reads Idle).
- 2026-12-02 (PM, review round 1) — A render cancelled before it is taken still runs `startRender`'s side effects (knobs frozen, the beforeRender/afterRender callbacks, a sequential writer opening its output) but renders no frame; accepted, since the start/stop pair stays balanced and the queue advances through the normal stop path. The abort-everything call also marks a render queued while the previous abort is still finishing; a plain cancel (keep oldest) does not, so a repeated cancel click never cancels the next queued render.
- 2026-12-03 (PM) — Merged as PR #482 (6a8a9d3628) on run 47008643929 after merging main (M708 touched the same scheduler files): attempt 2 green, attempt 1 failed only on the known MoonRay timeout (M678), merged past it per the user's rule.
