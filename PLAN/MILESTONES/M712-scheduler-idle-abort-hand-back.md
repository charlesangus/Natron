# M712 - Scheduler Idle Abort Hand-Back

In `GenericSchedulerThread::run()`, an abort can land after the thread has decided to go idle but before it writes the idle state. A task queued in that window goes into `queuedTaskWhileProcessingAbort`, and the next reset only moves that queue back when the state is Aborted, so the task is stranded until a later abort moves it (a writer render that never starts). Found fixing M703 - Writer Cancel Before Start; pre-existing.

## Scope

**In:**
- The idle transition and the abort-queue hand-back become atomic, so no queued task is stranded.

**Out:**
- Changing abort semantics or latency for any other state.

## Phase 712.1: Close the idle window

- [ ] M712.P1.T1 — Make the idle transition and abort-queue hand-back atomic
  - files: Engine/GenericSchedulerThread.cpp (GenericSchedulerThread::run and its reset path), Engine/GenericSchedulerThread.h
  - approach: Hold the scheduler mutex across the decision to go idle and the idle-state write, and have the idle transition (or the reset) move `queuedTaskWhileProcessingAbort` back to the task queue regardless of whether the state is Aborted. Keep the abort path non-blocking.
  - verify: Existing Tests/SchedulerAbortLatency_Test.cpp passes unchanged.
  - size: L

- [ ] M712.P1.T2 — Add a stop-window regression test
  - files: Tests/SchedulerAbortLatency_Test.cpp (or a new Tests/GenericSchedulerThread_Test.cpp registered in the same CMake list)
  - approach: Use a test hook or a scheduler subclass that pauses between the idle decision and the idle write, queue a task and abort inside that window, release, and assert the task runs without a later abort.
  - verify: The test fails on the pre-fix scheduler and passes after M712.P1.T1.
  - size: M

**Verification gate:** the new stop-window test and the scheduler gtests pass in the debug build; PR CI green.
