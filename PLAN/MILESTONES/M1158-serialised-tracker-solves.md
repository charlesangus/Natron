# M1158 - Serialised Tracker Solves

A Tracker transform solve can start while another is running and replace the request (`lastSolveRequest`) the first one's worker threads are still reading. At most one solve should run per Tracker, and the latest settings should win.

Found in M489 - Curve Sources From Shapes, Tracks And Cameras, whose driven re-solves already wait for a running solve (`TrackerContext::runScheduledDrivenSolve`). No other trigger does. Line numbers are from `origin/feature/f32-channel-networks`; this waits for F32 - Curve Networks to land so that it builds on that code.

## Scope

**In:**
- Every caller of `TrackerContext::solveTransformParams()`: knob changes (`TrackerContext.cpp` ~1071-1092), driven centres (~1236) and the end of a tracking run (`onSchedulerRunEnded`, ~1625).
- Both solvers: transform and corner pin.

**Out:**
- The solver maths and its results.

**Edge cases:**
- Several changes during one solve cause one further solve, with the settings as they are when it starts.
- A cancelled solve writes no result, and its progress bar still ends.
- The end of a tracking run asks for a solve while another is running: the run's job ends, and `trackingJobFinished` fires, only after the run's own solve has written its result. The superseded solve must not end it early.
- Motion type set to None, or the last marker removed, during a solve: the running solve is cancelled and nothing replaces it.
- The node or project closes during a solve: no worker reads freed data.

**Assumptions:**
- `setSolverParamsEnabled(false)` greys out the knobs during a solve in the GUI, so the race is reached through marker edits, scripts and driven values. Confirm it in T1.

## Phase 1158.1: One solve at a time

- [ ] M1158.P1.T1 — Failing test for overlapping solves
  - files: new `Tests/TrackerSolve_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a Tracker with several keyed markers over a long range; start a solve, change a setting before the event loop delivers `finished()`, then pump until idle. Expect the result to equal that of one solve with the final settings, for the transform and the corner pin. Add a case for the end of a tracking run during a solve.
  - verify: fails, or reports a race under a thread sanitizer, before T2.
  - size: M
- [ ] M1158.P1.T2 — Solve requests cancel and follow the running solve
  - files: `Engine/TrackerContext.cpp` (`solveTransformParams` ~1263, `runScheduledDrivenSolve` ~1238, `onSchedulerRunEnded` ~1625), `Engine/TrackerContextPrivate.{h,cpp}` (watcher slots ~2628-2643, `endSolve` ~2680)
  - approach: when a watcher is live, `solveTransformParams()` cancels its future, records that another solve is wanted and returns before it resets any knob or request field. The finished slots skip writing results when the future was cancelled, call `endSolve()`, then start the wanted solve. Carry the tracking run's id through to the follow-up solve. Replace `runScheduledDrivenSolve`'s 20 ms polling with this path. Never block the main thread.
  - verify: T1 passes.
  - size: L
  - depends: M1158.P1.T1
- [ ] M1158.P1.T3 — Destruction during a solve
  - files: `Engine/TrackerContextPrivate.{h,cpp}`, `Tests/TrackerSolve_Test.cpp`
  - approach: on teardown, cancel the live future and wait for its in-flight items before the request's data is freed.
  - verify: a test that removes the Tracker during a solve passes with `--gtest_repeat=100`.
  - size: M
  - depends: M1158.P1.T2

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test TrackerSolve:40 --gui "Tests/gui/m177_tracking_modal.py Tests/gui/m152_track_links_copy.py"` green; PR CI green. No UAT.
