# M1211 - MoonRay Test Flakes

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).
Blocked on: elaboration at claim time; it edits `Tests/Scene/USDRenderMoonRay_Test.cpp`, which M810 - MoonRay Startup Stall Bound and M972 - Denoised MoonRay Grain And Cycles Dark Arc also edit.

Follow-up of M1191 - Gate Flakes Round 6 (natron-executor-4, 2026-12-31). Fix two `USDRenderMoonRayTest` flakes:
- `RerunIsIdentical` differs at pixel 466 (0.0493 vs 0.0691), on release remote gates 53043412467 and 52684947827.
- The abort cases fail under parallel repeat on main: a 150 s stall in 'render after abort', and misses of the 2.5 s `kShutdownBound`. The evidence is `.local/tmp/flake-evidence/usdrender-moonray-abort-baseline-main-2026-12-31.log` and runs 53000085430, 52993993142 and 53000268397.

Draft tasks from M1191 (re-check at claim):

- [ ] M1211.P1.T1 — Fix USDRenderMoonRayTest.RerunIsIdentical pixel 466
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp`, the MoonRay render path it compares
  - approach: two runs of one scene differ at pixel 466 (0.0493 vs 0.0691), then 557. Find the nondeterminism (seed, thread order, resume between passes) and remove it; never loosen the comparison. Start from what M1168 - Gate Flakes Round 5 ruled out.
  - verify: 50 release repeats with no FAILED; a remote gate shows no retry.
  - size: M

- [ ] M1211.P1.T2 — Make the USDRenderMoonRayTest abort cases hold under load
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (the abort cases and `kShutdownBound`), the MoonRay abort path only if the stall in 'render after abort' is a real bug
  - approach: first find why the render after an abort stalls 150 s, since that is a hang, not a slow runner: a process not reaped, or an engine still held. Fix that in code. Then cut `AbortOfALargeFrameReturnsPromptly`'s frames to the smallest size that still exercises a long render, and set the shutdown bounds from the measured cost under parallel load. This is a process-exit time rather than a correctness tolerance, so a wider bound is acceptable when the cause is plain process teardown.
  - verify: `--repeat-test '^USDRenderMoonRayTest$:50' --repeat-parallel 6` (debug) with no FAILED iteration.
  - size: M

