# M908 - MoonRay First Pass Blocks Cancel

Open question: When a MoonRay render is aborted during its first pass, should Natron (1) abandon the pass, so `render()` returns at once while the pass runs to its end on the render thread and its result is dropped, (2) make the first pass much shorter (one sample, small buckets), or (3) do both? This milestone is written around (1), the recommended option. On 2026-12-18 the user deferred M678's review finding 0 to this milestone. The executor recorded that choice as option 1 (inbox, natron-executor-6), but M678's own file records only the deferral, so the choice needs confirming.

A MoonRay render aborted during its first render pass returns only when that pass ends. M857 - MoonRay Deep Abort Timing Flake measured where the time goes (gate run 49961979438, `HydraRender::getStartupTiming()`):
- the reaper wait was 0 s;
- `newEngine` took at most 0.015 s;
- the first pass took 0.65-2.23 s on CI, and up to 3.7 s under repeat load.

The first pass is the first `renderGuarded()` call, which wraps `UsdImagingGLEngine::Render()`, in the path-tracer loop of `RenderThread::renderEngine`'s render (`Engine/Nodes/Scene/HydraRenderImpl.cpp` ~3763-3775 on main 963373c198, where `gStartupFirstPassSeconds` is recorded). MoonRay cannot stop a pass part-way. `RenderCancel::request()` stops the engine, but `render()` still waits in `RenderThread::runAndWait` (~1997-2030) until the job returns.

Two other things depend on the same wait. M678 - MoonRay Hang And SceneWorker Threads added a no-progress watchdog to `runAndWait`: `ProgressWatch::fireIfStalled` cancels the render, then the wait goes on until the job returns. A pass that ignores cancel therefore still blocks the caller (PR #714 review, finding 0). The two abort tests `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` fail on this whenever runners are loaded, on branches that touch no render code (see Evidence). Project rule: every renderer cancels quickly on abort.

## Options

**(1) Abandon the pass on cancel (recommended).**
- How it works:
  - The job's state moves off the caller's stack onto the heap: the request copy, the `RenderCancel`, the progress watch and the outputs.
  - Once a cancel or a watchdog stall is seen, `runAndWait` stops waiting and returns "cancelled".
  - The job keeps running on the render thread until the delegate's `Render()` returns. It then takes the existing cancelled-pass path, where `discardEngine` hands the engine to the reaper, and its results are dropped.
  - The next job on that thread queues behind it, as every job already does. Its caller waits cancellably, and a job that is cancelled while still queued is skipped when its turn comes.
- Pros:
  - `render()` returns within the poll interval (20 ms) of the abort for every delegate, whatever the delegate does.
  - It also fixes the watchdog's stuck case.
  - It needs nothing from hdMoonray.
- Cons and implications:
  - The abandoned pass keeps using CPU and memory until it ends (seconds), so the next render on that thread starts that much later. That wait is cancellable, but it is real.
  - Every render job that captures caller-stack state by reference has to be rewritten to copy in and copy out: `render`, `renderWindow`, `recordDeviceWindow`.
  - A scene write waiting on the render thread's quiesce still waits for the pass, as it does today.

**(2) A much shorter first pass.**
- How it works: MoonRay's first `Render()` renders one sample with small buckets, and later passes go on to the requested samples.
- Pros:
  - The abort waits less, and the render uses less CPU after the abort.
  - No threading change.
- Cons and implications:
  - It depends on hdMoonray honouring per-pass settings during progressive rendering. That is unverified.
  - The measured first pass includes scene sync and Arras session start, which a smaller sample count does not shorten. The gain may be small, and that needs measuring before anyone builds on it.
  - The bound becomes "however long a one-sample pass takes", which grows with scene size. On a heavy scene or a loaded machine it still exceeds a second.
  - It does not fix the watchdog's stuck case (finding 0), nor a delegate that hangs.

**(3) Both.**
- Pros: a prompt return, and less wasted CPU after an abort.
- Cons and implications:
  - It is the work of (1) plus the measurement and settings work of (2), and (2) carries the hdMoonray risk above.
  - (2) can follow later as its own milestone if (1)'s abandoned passes turn out to cost too much.

## Scope

**In:**
- `RenderThread` jobs can be abandoned. The state a job touches is heap-held and shared between the caller and the render thread. The caller returns within one poll of a cancel or a watchdog stall, without waiting for the job.
- `HydraRender::render`, `renderWindow` and `recordDeviceWindow` (the CPU-thread render paths) run on it for delegates other than Storm.
- M678's no-progress watchdog returns its stall failure at once, even when the job ignores the cancel.
- Tests:
  - a test-only task that ignores cancel, on its own and under the watchdog;
  - a render queued behind an abandoned pass that is cancelled while queued;
  - the two MoonRay abort tests passing under repeat load with their 1 s bounds unchanged.
- A diagnosis of the 40.8 s / "3451 passes" next-render form seen after a reaped session's teardown.

**Out:**
- A shorter first pass (option 2), unless the user picks (2) or (3).
- Widening either 1 s bound, or calibrating it against runner load (suggested in the inbox for M571/M579's gates). Rejected because renders must cancel fast.
- The Storm thread and `withRender`/`withContext`: Storm stops between its passes, and its jobs hold the GL context.
- `ProgressiveRender`'s own worker thread, which already detaches on reset.
- The MoonRay deep tolerance flakes (`OpacityOnly*`, `VolumeCompressionResMergesFogSamples`, `FogBehindAPresenceCard*`) and `NatronUtilityRasterPart4` (M835 - Gate Flakes And Weak Checks).

**Edge cases:**
- **A cancel arrives while the job is still queued:** the job is marked abandoned, never runs, and the caller returns at once.
- **Several renders are abandoned back to back:** each queued job runs in turn, or is skipped if it was cancelled before it started. The thread is never re-entered and never runs two jobs at once, so the engine cache keeps a single user.
- **An abandoned job ends with a result:** the result is dropped. The engine follows the cancelled-pass path (`discardEngine` ~2123, onto the reaper for Cycles/MoonRay).
- **An abandoned job throws:** the exception is caught on the thread and dropped, as today.
- **Process exit and `releaseAllCpuEnginesAndWait`:** these drain the queue, so they wait for an abandoned pass. That is acceptable at exit.
- **The request's `aborted` callback:** it is polled only on the calling thread, so the heap copy of the request carries no callback.
- **The watchdog fires on a pass that later ends normally:** the result is dropped, and the stall failure stands.
- **The reaper's capacity is full (8):** the engine is destroyed inline, as in M857. Unchanged.

**Assumptions:**
- Nothing the render-thread side of a job touches after an abandon lives on the caller's stack, other than what this milestone moves to the heap. The `Request` payload (`ScenePayload`) owns its layers when copied.
- The 3451 "passes" of the slow next render are `entry.trace.passes`, which counts the poll loop's `Render()` calls (~3764), not samples.

## Evidence

Failures of `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (Large) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (Deep), all on branches that change no MoonRay code:

- **48274597761:** M856 gate, 2026-12-09. Deep 1.23 s, passed on rerun. This was M857's trigger.
- **49961979438:** M857 timing gate. First pass 0.65-2.23 s, reaper wait 0 s, `newEngine` ≤ 0.011 s.
- **49940532277, 49958915223:** M366. Deep failed 1 time in 12 (2159 ms, 4 runs in parallel), with "Message Dispatcher exiting: socket was disconnected" in the output.
- **49943820036:** M836 PR CI (debug). Large 1.97 s, failed its retry too.
- **49951675597, 49967211393:** M834 PR CI. Large 1.52 s then 1.74 s, and 1.79 s, failing retries. Main passed CI at the same base f0f9b544e1, so the failure is load-dependent.
- **49972854380:** M290 release gate. Large 1.051 s, failed on retry. The next render took 40.8 s with "3451 passes" despite `pixelSamples(2)`, right after "oldRenderContextCleanup thread shutdown" (`ctest-shard1.log` ~2103-2117).
- **50059964060:** M875 PR CI (debug). Large 45.8 s, on a branch that predates M857.
- **No run id:** M571 gate 1 (Large 1.21 s), and M579 gate 3, where Large failed on retry.
- **50184461824:** M835 fast gate. Large 1.142 s, failed on rerun.
- **50219104172:** M835 PR CI (debug). Deep 1882 ms, failed its retry. Large failed, then passed on retry.
- **50268557063:** M866 fast gate. Large failed, including its retry.
- **50372437503:** M852 PR CI. Large failed, then passed on retry. It also fails then passes in main's last three CI runs.
- **50379153183:** M678 repeat run. Large failed on rerun, and the Deep repeat stopped at iteration 1. First pass 1.68-1.92 s under load, and the abort took 0.12 s on an idle runner.

## Phase 908.1: Abandonable render jobs

- [ ] M908.P1.T1 — Heap-held jobs that a caller can abandon on `RenderThread`
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`class RenderThread` ~1923, `post` ~1960, `runAndWait` ~1997, `run`; `class RenderCancel` ~1018), `Engine/Nodes/Scene/HydraRenderImpl.h` (test hook declaration), new `Tests/Scene/HydraRenderAbandon_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - Add a shared job state, held by a `std::shared_ptr`. It holds:
      - the run function;
      - an `abandoned` atomic;
      - the done promise and the failure string;
      - a `std::shared_ptr<RenderCancel>`.
    - Add a `runAbandonable(state, error, whileWaiting)` alongside `runAndWait`. The posted lambda captures only the `shared_ptr`, and skips `run` if `abandoned` is already set when the job starts.
    - The caller polls every 20 ms. Once `cancel->requested()` is true, it sets `abandoned` and returns false with "The render was cancelled." in `*error`, without waiting for the job. A job that finished in the same poll is still taken as finished.
    - Keep `runAndWait` for the Storm and context jobs.
    - `RenderCancel` must outlive both sides, so callers make it with `std::make_shared`. `Attachment` keeps its raw-pointer contract within the job.
    - Add a test-only hook, e.g. `HydraRender::runOnCpuThreadForTests(std::function<void(const std::function<bool()>& cancelled)> task, const std::function<bool()>& aborted, std::string* error)`. It runs `task` as an abandonable job on the CPU render thread, and returns how long the caller waited after the abort.
  - verify: New gtests in `HydraRenderAbandon_Test.cpp`. Use the bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
    - A task that sleeps 3 s and ignores cancel, aborted at 100 ms: the hook returns within 0.2 s of the abort with "cancelled".
    - A second task posted straight after starts only once the first has ended, and an abort while it is queued returns within 0.2 s.
    - A task cancelled while queued never runs (a flag it would set stays unset).
    - A task that finishes before any abort returns its result as before.
  - size: L

- [ ] M908.P1.T2 — CPU-thread render paths copy in and out of the job state
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`render` ~5240-5275, `renderWindow` ~5351-5400, `recordDeviceWindow` ~5521-5700, `pollAborted` ~5202)
  - approach:
    - For requests routed to a non-GL `RenderThread`, build the job state with copies of everything the job reads:
      - the `Request` with `aborted` cleared;
      - the plane window;
      - the thread budget.
    - The job writes its outputs (`Result`, pixels, prim paths, device resources, error) into the state. The caller copies them out only when the job finished and was not abandoned.
    - `pollAborted` drives the shared `RenderCancel`.
    - The job's `ExportAbortScope` and `renderEngine(..., cancel.get(), ...)` take the heap cancel.
    - Requests routed to the Storm thread keep `runAndWait` unchanged.
    - Leave the cancelled-pass handling (`discardEngine`, reaper) as it is. An abandoned MoonRay job still discards its engine when its `Render()` returns.
  - verify:
    - `ctest -R 'USDRender|HydraRender|NatronUtility|Cycles|MoonRay'` passes.
    - `AbortOfALargeFrameReturnsPromptly` and `AnAbortedDeepRenderReturnsWithinASecond` print an abort latency under 0.1 s on an idle run.
    - Review confirms that no job lambda on these paths captures a caller-stack variable by reference.
  - size: L

- [ ] M908.P1.T3 — The no-progress watchdog returns at once on a job that ignores cancel
  - files: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`ProgressWatch`, `fireIfStalled` ~1265-1305 on M678's branch, its use in `runAndWait` ~2215-2260), `Tests/Scene/HydraRenderWatchdog_Test.cpp` (from M678)
  - approach:
    - Move the `ProgressWatch` into the abandonable job state, so the render thread's `_watch` pointer refers to heap memory that outlives the caller.
    - When `fireIfStalled` returns a failure, `runAbandonable` marks the job abandoned and returns the stall failure at once. It does not wait for the job, as it does today.
    - Keep the "made no progress for N s and was stopped" text and the log paths.
  - verify: A new case in `HydraRenderWatchdog_Test.cpp`, using old gtest only:
    - `setNoProgressLimit(200 ms)`, then a task under `watchedForTests` (or T1's hook armed as a MoonRay render) that sleeps 5 s, ignores cancel and reports no progress.
    - The call returns the stall failure within 0.5 s.
    - A following job runs once the task has ended.
    - M678's existing watchdog cases still pass.
  - size: M

## Phase 908.2: Abort tests and the slow next render

- [ ] M908.P2.T1 — MoonRay render queued behind an abandoned pass
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (near `AbortOfALargeFrameReturnsPromptly` ~617 and `AReleasedEngineDoesNotBlockTheRenderThread` ~703), `Tests/Scene/CancelLatencyTestUtils.h` (`renderAbortedIntoFirstPass` ~48)
  - approach:
    - Add a `USDRenderMoonRayTest` test. Abort a large-frame render of owner A into its first pass. Straight away, render owner B and abort it at 100 ms while it waits behind A's abandoned pass. Expect both aborts to return within 1 s.
    - A third, unaborted render at `pixelSamples(2)` then succeeds.
    - In both existing abort tests, add to the `[ ABORT    ]` lines whether the pass was abandoned, i.e. the job was still running when `render()` returned. Expose this through `HydraRender::getStartupTiming()` or a counter.
    - Keep both 1 s bounds. Old gtest only.
  - verify: `ctest -R USDRenderMoonRay` passes. The new test prints both abort latencies.
  - size: M

- [ ] M908.P2.T2 — Diagnose the 40.8 s next render after a reaped session's teardown
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`AbortOfALargeFrameReturnsPromptly`, the "render after abort" phase ~645-665), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (`targetSamplesOf`, MoonRay settings handling in `makeEngine` ~3249-3260 and ~3368-3390)
  - approach:
    - Extend the "next render" `[ ABORT    ]` line:
      - `result.trace.samples`;
      - the new engine's target samples;
      - the time to the first pass;
      - whether the reaper was still destroying the old session (`EngineReaper::isIdle()`) when the render began.
    - Rename "passes" to "polls" in that line. `trace.passes` counts `Render()` calls.
    - If the new engine is shown keeping the aborted render's 4096 samples, fix how MoonRay settings reach a new engine. If the time is CPU contention with the old session's teardown, record that in `## Decisions`. Then add a bound: the next render at 2 samples finishes within 10 s.
  - verify:
    - The gate repeat below prints the new fields.
    - In every iteration the next render's target samples are 2 and it finishes within the bound. Otherwise the cause is recorded in `## Decisions` and a fix lands in this task.
  - size: M

**Verification gate:**
- A remote gate passes: `tools/ci/remote/build.sh release --tests --repeat-test '^USDRenderMoonRayTest$:20'`.
- A follow-up run passes `--repeat-test '^USDRenderMoonRayDeepTest$:20'`. `build.sh` takes one `--repeat-test`.
- No iteration has a FAILED line (grep FAILED; don't count PASSED).
- Every printed abort latency is under 1 s.
- PR CI (debug) is green.
- `HydraRenderAbandon_Test` and `HydraRenderWatchdog_Test` pass in the full ctest.

## Decisions

- 2026-12-17 — Release fix only in M857 (user). The first-pass wait goes to this follow-up. The options put to the user were: abandon the pass, a shorter first pass, both, or M857's fix alone. The two abort tests stay known flakes until this lands.
- 2026-12-18 — M678's review finding 0 is deferred here (user): a render that ignores cancel still blocks `runAndWait` after the watchdog fires. This milestone covers that case, with a test using a task that ignores cancel. The executor's note records option 1 (abandon with heap-held state) as the user's choice. That choice is unconfirmed; see Open question.
- 2026-12-18 — Planned around option 1 (planner). It is the only option that bounds the abort independently of the delegate and of scene size, and it also fixes the watchdog case. Option 2 can follow as its own milestone if abandoned passes cost too much.
