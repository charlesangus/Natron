# M959 - RenderScheduler Concurrent Test Latch

`RenderSchedulerConcurrentTest.ViewerAndWriterAtDifferentFramesShareOneEntry` (`Tests/RenderSchedulerConcurrent_Test.cpp` ~961) is meant to prove that a viewer render and a writer render at different frames overlap and share one cache entry. Nothing makes them overlap: the file's `control()` latch does not apply to Constant or Grade, so the two renders can run one after the other and the test still passes. Raised by natron-executor-5 from M201 - Trimap Removal review finding 9 (inbox 2026-12-18).

## Scope

**In:**
- Making the two renders in that test provably overlap, and asserting that they did.

**Out:**
- The file's other tests.
- Scheduler changes: if the latched test fails, the failure goes to the inbox as a product bug with its log, and is not fixed here.

**Edge cases:**
- A latch that never releases would hang the suite: every wait has a guard timeout that fails the test by name.

## Phase 959.1: Latch the overlap

- [x] M959.P1.T1 — Hold the viewer render in flight while the writer renders
  - files: `Tests/RenderSchedulerConcurrent_Test.cpp` (`ViewerAndWriterAtDifferentFramesShareOneEntry` ~961, and the latched test effect and `control()` the file's other overlap cases use)
  - approach: put a latched test effect upstream of the Grade (the one the file's other overlap cases use, or a minimal one beside it). Hold the viewer render at the latch until the writer render has started, then release. Or count renders in flight inside the test effect and assert that the maximum reached 2. Either way, the new assertion must fail when the renders run one after the other. Bundled old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the test passes 30 times in a row (`--gtest_repeat=30`, count FAILED lines, never PASSED). With the latch released before the writer starts (a temporary local edit), the overlap assertion fails.
  - size: M

**Verification gate:** the suite green in a fast gate (`build.sh --tests`), and the temporary non-overlap control failing as expected, noted in the commit message.

## Decisions

- 2026-12-24 — Gate 1 (run 51615679311, 7e2cd53eeb) green 1703/1703 with the test 30/30 repeats; negative control (latch released before the writer, run 51628011845 on d5a0ec1204) fails only the new overlap assertion (maxInFlight 1, expected 2) every iteration.
