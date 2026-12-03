# M712 - Scheduler Idle Abort Hand-Back

In `GenericSchedulerThread::run()`, an abort can land after the thread has decided to go idle but before it writes the idle state. A task queued in that window goes into `queuedTaskWhileProcessingAbort`, and the next reset only moves that queue back when the state is Aborted, so the task is stranded until a later abort moves it (a writer render that never starts). Found fixing M703 - Writer Cancel Before Start; pre-existing.

## Scope

**In:**
- The idle transition and the abort-queue hand-back become atomic, so no queued task is stranded.

**Out:**
- Changing abort semantics or latency for any other state.

## Phase 712.1: Close the idle window

- [x] M712.P1.T1 — Make the idle transition and abort-queue hand-back atomic
  - files: Engine/GenericSchedulerThread.cpp (GenericSchedulerThread::run and its reset path), Engine/GenericSchedulerThread.h
  - approach: Hold the scheduler mutex across the decision to go idle and the idle-state write, and have the idle transition (or the reset) move `queuedTaskWhileProcessingAbort` back to the task queue regardless of whether the state is Aborted. Keep the abort path non-blocking.
  - verify: Existing Tests/SchedulerAbortLatency_Test.cpp passes unchanged.
  - size: L

- [x] M712.P1.T2 — Add a stop-window regression test
  - files: Tests/SchedulerAbortLatency_Test.cpp (or a new Tests/GenericSchedulerThread_Test.cpp registered in the same CMake list)
  - approach: Use a test hook or a scheduler subclass that pauses between the idle decision and the idle write, queue a task and abort inside that window, release, and assert the task runs without a later abort.
  - verify: The test fails on the pre-fix scheduler and passes after M712.P1.T1.
  - size: M

**Verification gate:** the new stop-window test and the scheduler gtests pass in the debug build; PR CI green.
- 2026-12-02 (PM, from the implementer) — Deviation from the T1 approach: the idle decision is not held under the scheduler mutex (it is made in `resolveState()`, which takes `abortRequestedMutex` itself; QMutex isn't recursive). Instead the reset section that already holds `enqueuedTasksMutex` + `abortRequestedMutex` always hands `queuedTaskWhileProcessingAbort` back to `enqueuedTasks` and writes Idle in the same section; an abort landing in the window counts and is reset at the idle write, so tasks queued meanwhile run unaborted after the earlier ones. Turning such an abort into Aborted was rejected: that path clears in-order tasks queued before the abort. Branch starts from M703's branch; merges after M703. New stop-window point `eStopWindowStateDecided`.
- 2026-12-03 (PM, review round 1) — `quitThread()` also drops `queuedTaskWhileProcessingAbort` and reports it through `onQueuedTasksDropped()`, so a task queued during an abort can neither strand nor run after a quit. An abort-everything request counted in the idle window (flag `abortOfQueuedTaskRequested`, under `abortRequestedMutex`) marks the task the thread takes next — taken before the post-abort queue is handed back — with M703's `_abortedBeforeTaken`; a plain cancel never does. Left for a follow-up (inbox): on a skip-to-most-recent scheduler, an abort-everything sent while a task runs, with B queued before it and nothing after, lets B run in full through the Aborted path.
- 2026-12-03 (PM) — Merged as PR #494 (a3e0342c93) on run 47037961592: attempts 1 and 3 green; attempt 2 failed only on the MoonRay progressive-test flake (now M725).
