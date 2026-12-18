# M906 - Gate Flakes Round 2

Successor to M835 - Gate Flakes And Weak Checks (done, squash-merged 2026-12-18 as 0332904be6). Since M835 was planned, the inbox has collected about 90 flake reports from remote gates and PR CI on branches that do not touch the failing code. Most are retry-green, but a growing share fail the ctest retry as well and block gates outright. This milestone takes them one recurring test family at a time, roughly by report count:
- the MoonRay deep fog tolerance family (about 47 reports);
- `WarpChainAbortLatencyTest` (11);
- the NatronUtilityRaster suites (14);
- `USDRenderViewerRefineTest` (8);
- `Backends/NatronUtilityCancelLatency` (5);
- `USDComponentThumbnailTest` (4);
- the tests with two or three reports.

Each phase works from the recorded evidence (run ids, failure lines, the numbers in the failure messages) to a root cause, then fixes the product or, where the test measures the wrong thing, the check. A tolerance or timeout moves only when the diagnosis shows the bound itself is wrong, and the reason is recorded in `## Decisions`. A last, low-priority phase runs the negative-control gates M835's review asked for. `## Evidence` lists every report by run id so none is lost.

Two families were already fixed on main by M835, after most of their reports were filed:
- **WarpChain:** the "Roto never reached RotoFeatherRows" retry is in `measure()`.
- **ViewerRefine:** Cycles' early "converged" is now held for "Rendering Done" in `HydraRenderImpl.cpp`.

Every WarpChain and ViewerRefine report below comes from a branch whose head does not contain 0332904be6 (checked with `git merge-base --is-ancestor` where the SHA was recorded). So those two phases start by checking main before diagnosing anything.

## Scope

**In:**
- MoonRay deep fog family in `Tests/Scene/USDRenderMoonRay_Test.cpp` (`USDRenderMoonRayDeepTest`):
  - `OpacityOnlyGivesFogTheCoverageOfFull` (~3522, bound ~3561);
  - `VolumeCompressionResMergesFogSamples` (~3567, bound ~3622);
  - `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (~3459, bound ~3516);
  - `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` (~3851, bound ~3928);
  - `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` (~3729, bound ~3845).
- `WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort` (`Tests/Native/WarpChainAbortLatency_Test.cpp`, `measure()` ~549-680, assertion now ~670, was :641), checked on main first.
- Suites that exceed or approach the 300 s ctest timeout under 4-way load: `NatronUtilityRasterPart3`, `NatronUtilityRasterPart4` and `NatronUtilityAovFilm`.
- `Backends/NatronUtilityCancelLatency`: its suite timeouts, and the one `/4` (RasterFilm) case failure.
- `USDRenderViewerRefineTest` (`Tests/Scene/USDRender_Test.cpp` ~5013-5700), checked on main first.
- `USDComponentThumbnailTest.AKnobChangeCancelsTheWriteThumbnailInFlight` (`Tests/Scene/USDComponentThumbnail_Test.cpp` ~1245-1269).
- Tests with two or three reports that live on main:
  - `RenderIsolation`;
  - `GeoWrangleGpuTest`;
  - `ParticleSolverGpuGraphTest`;
  - `USDRenderMoonRayLooksTest`;
  - `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples`, verify-only, since M846 - USDRender Refine Stale Owner Fix landed after its reports.
- The M835 negative-control gate runs (inbox 2026-12-18, low priority).

**Out:**
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond`. MoonRay's uncancellable first pass belongs to M908 - MoonRay First Pass Blocks Cancel. Their reports are not in `## Evidence`.
- `PhotoFilterPerf.Query100kUnder200ms`: `Tests/PhotoFilter_Test.cpp` is not on main, only on `feature/f45-photo-library` and its milestones. Owner: F45 - Photo Library (inbox L169-171, L188-191).
- `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync` and `USDTexturePaintTest`: `Tests/Scene/USDTexturePaint_Test.cpp` is not on main. Owner: F11 - Texture Painting / M879 - Texture Painting UAT Round 2 (inbox L222-224, L497-499).
- Single-report flakes. They stay listed under `## Evidence` to watch, and are not worked here:
  - `GeoSpreadsheetOrderTest`;
  - `USDRenderNodeTest`;
  - `USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer`;
  - `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17`.
- MoonRay render-never-completes hangs: M678 - MoonRay Hang And SceneWorker Threads.
- The m709 float-pane timing (owner M845, done) and every GUI script failure (M907 - Main GUI Script Failures).
- Raising a cancel-latency bound: renders cancel fast.

**Edge cases:**
- **Load:** a flake that only shows on a loaded runner is reproduced under load (`--repeat-parallel` above the core count). A pass on an idle box proves nothing.
- **Counting:** count `FAILED` lines or `test.sh`'s "passed X of Y" line, never PASSED lines. A failing iteration still prints PASSED for its other cases.
- **Repeats stop early:** the repeat tool repeats a whole suite and stops at the first failure. `USDRenderMoonRayDeepTest` repeats must filter out the two first-pass abort cases (as M678's repeat gate did), or they end the run at iteration 1.
- **Runner dependence:** several MoonRay deep failures returned the identical number on different branches (worstDeep 0.0807453 in runs 49323580741 and 49335287459, and again in M678's repeat 50379153183). Gates A and B on the same base passed. A result that varies by runner and not by branch is checked for runner properties: CPU model and ISA, core count, the MoonRay ISPC target.
- **Debug:** debug is slower and defines NDEBUG. Bounds written in samples or counts hold there; bounds in milliseconds may not.

**Assumptions:**
- `build.sh --tests --repeat-test <Suite>:<n> --repeat-parallel <k>` with `--repeat-env NATRON_TEST_PROBE=1` (added by M835) is how every repeat in this file runs. Repeats are remote (`qrun.sh` without `--slot`).
- The MoonRay renders in these tests are seeded, so two renders of one scene with one sample count give the same pixels. The diagnosis in Phase 906.1 confirms or refutes this first: many fixes below depend on it.

## Phase 906.1: MoonRay deep fog tolerance family

- [ ] M906.P1.T1 — Capture what each MoonRay deep render actually rendered
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (`renderDeepAndColour` ~3376, `worstDifferences` ~3436, the five tests in Scope), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (the progressive pass loop ~3700-3990 and its MoonRay converged path; `moonRaySamplesOf` ~529-560; `readDeepResource` ~2967; the result readout ~3022-3060; the existing `[  PROBE   ]` line ~4013)
  - approach:
    - Behind `NATRON_TEST_PROBE`, print one line per MoonRay render with:
      - the engine build count;
      - the pixel-sample setting the engine was made with;
      - `trace.passes` and `trace.samples`;
      - the last `percentDone`, and whether `IsConverged` was true;
      - an image/sequence counter or `totalClockTime` (`moonRayArrivalOf`) at the time the beauty and the deep resource were each read;
      - a 64-bit hash of the beauty buffer and of the deep buffer.
    - Hashes and counters only. Never dump pixel data.
    - In the tests, print the worst pixel's samples on failure, as `FogBehindAPresenceCardHeldOutByACard...` already does (~3820-3838), for the other four tests too.
    - Then run `--repeat-test USDRenderMoonRayDeepTest:30` with the two abort cases filtered out:
      - once on release at `--repeat-parallel 8`;
      - once on debug at `--repeat-parallel 6`;
      - once on release at `--repeat-parallel 1`, to separate load from runner.
    - Record each runner's CPU model and flags (`/proc/cpuinfo` model name and avx512 presence) in the log.
    - Keep the logs under `.local/tmp/m906-p1-evidence/`.
  - verify: the three repeat runs completed, and the evidence directory holds per-render probe lines for at least one failing iteration of each of the five tests, or the run shows 0 failures for a test (record that). A Decisions entry lists the per-test fail counts per configuration.
  - size: L

- [ ] M906.P1.T2 — Name the cause of each deep failure mode
  - files: the T1 evidence; `Engine/Nodes/Scene/HydraRenderImpl.cpp`; the hdMoonray deep AOV path (find it from `kHydraDeepAovSettingContent`, `kHydraDeepAovSettingFlatUnread`); `Engine/Nodes/Scene/MoonRaySettings*` (how `pixel_samples` and the deep-content setting reach a new engine)
  - approach: decide, from T1's hashes and counters, which of these holds for each failure mode. Record the answer per test in Decisions, with the evidence. Do not change code here.
    - **Early read** (the leading candidate): beauty or deep was read before MoonRay's last pass landed. That gives two buffers from different passes of one render, or a "converged" frame short of its samples, as M835 found for Cycles at 63 of 64. It would explain:
      - `FogBehindAPresenceCardFlattens...` failing on deep against colour of the same render (rmse 0.00143 against 6e-4);
      - `OpacityOnlyGivesFog...` and `VolumeCompression...` differing by 0.046-0.125 at a different pixel each time, which is pass-level noise at 2 spp.
      Check whether `IsConverged`, which per the comment at ~529 says so only on the call after stats vanish, can be true while the deep resource still holds the previous image.
    - **Setting carried over:** a setting carries over from the previous engine. This is the 40.8 s / "3451 passes" render after a reaped session in M290's gate (run 49972854380, `ctest-shard1.log` ~2103-2117), where the new engine seems to have kept the old 4096-sample setting. For `OpacityOnlyDrawsNoLight...`, check whether the Full render after Opacity Only inherits the opacity-only content. Its fixed 0.0807453 on some runners points to a deterministic difference, not noise.
    - **Runner-dependent output:** the same scene renders differently on different CPU ISAs or core counts. Compare `before` and `after` hashes on a passing and a failing runner.
    - **Genuine sampling noise** between two independent renders with different seeds. If this holds, the test compares two stochastic estimates with a bound below their noise, and the check is wrong, not the product.
  - verify: the Decisions entry names, for each of the five tests, the failure mode with T1 evidence (the probe lines of a failing iteration), and says whether product or test is wrong.
  - size: L

- [ ] M906.P1.T3 — Fix the product cause T2 found
  - files: as T2 names: `Engine/Nodes/Scene/HydraRenderImpl.cpp` (MoonRay converged and readout path), the engine settings path, or the openmoonray/hdMoonray fork if the early publish is there
  - approach:
    - **Early read:** hold the read until the deep resource and the beauty belong to the same, final pass. This is MoonRay's analogue of M835's Cycles "Rendering Done" wait, stopping on cancel. Add a deterministic regression check: a `HydraRender` unit test that fakes MoonRay stats, as the `CyclesFrameCheck.*` tests do, or a MoonRay test asserting that the probe's beauty and deep pass ids match.
    - **Setting carried over:** clear it when the engine is made, and add a test that renders Full after Opacity Only and checks the engine's effective content setting.
    - **Runner-dependent output:** fix nothing in the product. Record it and go to T4.
    - Never widen a bound in this task.
    - If T2 found no product cause, mark this task done with "no product cause (T2)" in Decisions.
  - verify: the new regression check fails with the fix reverted (record the run id in the commit message) and passes with it. `--repeat-test USDRenderMoonRayDeepTest:30` (abort cases filtered) on release at parallel 8 shows zero FAILED lines for every test whose cause was in the product.
  - size: L

- [ ] M906.P1.T4 — Make the remaining deep checks measure what they claim
  - files: `Tests/Scene/USDRenderMoonRay_Test.cpp` (the tests T2 found test-side)
  - approach: for each test T2 judged test-side, change the check, not its number:
    - **Two-render comparisons** (`OpacityOnlyGivesFogTheCoverageOfFull`, `VolumeCompressionResMergesFogSamples`) judge per-pixel alpha at 0.01 between two independent 2-spp renders. Compare against the measured noise of two Full renders of the same scene, as `OpacityOnlyDrawsNoLight...` already does with `repeatDeep`. Or compare per-pixel means over the fog region. Or raise the samples until the two estimates' noise is far below 0.01. Whichever is chosen, the test must still fail when Opacity Only drops the fog's transmittance; give it a check that a fog-less opacity render fails.
    - **Runner-dependent output:** compare renders made on the same runner in the same process, which they already are. Find which half differs, and make the test pin what it compares: the same engine settings and thread count for `before`, `repeat` and `after`.
    - Record each change and its reasoning in Decisions.
  - verify: `--repeat-test USDRenderMoonRayDeepTest:30` (abort cases filtered) on release at parallel 8 and on debug at parallel 6, zero FAILED lines. For each changed check, a temporary mutation that breaks the property it guards (for example, Opacity Only rendering without the fog) makes it fail once (run id in the commit message).
  - size: M

**Phase 906.1 gate:** the two repeats in P1.T4's verify plus a release repeat at parallel 1, zero FAILED lines across all five tests.

## Phase 906.2: WarpChain Roto abort probe

- [ ] M906.P2.T1 — Check the Roto abort flake on main, with M835's retry in place
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp` (`measure()` ~549-680, the attempt loop ~632-660, the `ASSERT_FALSE(outcome.finishedFirst || !reachedLoop)` ~665 and `ASSERT_GT(probe->units, 0)` ~670)
  - approach:
    - All 11 reports (see Evidence) failed at the old :641 on branches without 0332904be6, and so without M835.P1.T1's retry.
    - Run `--repeat-test WarpChainAbortLatency:30` on current main at `--repeat-parallel 8`, on release and then on debug.
    - **If both runs show zero FAILED lines:** record that in Decisions and mark P2.T2 done as not needed.
    - **If any iteration fails:** keep its log and its `[latency]` lines in `.local/tmp/m906-p2-evidence/`, with the attempt outcomes (finished first, aborted in setup, reached loop).
  - verify: the two repeat run ids and their FAILED counts are in Decisions.
  - size: M

- [ ] M906.P2.T2 — Make the probe deterministic if the retry is not enough
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp`; `Engine/AbortPollHook.h` (`AbortPollHook::reached`); `Engine/RotoFeatherRaster.cpp` (~285-293)
  - approach:
    - Only if P2.T1 reproduced. Replace the time-based abort (`kAbortAtFraction * unabortedMs`) for the own-loop check with an event-based one: the probe hook signals when `RotoFeatherRows` is first reached, and the test aborts on that signal.
    - The abort can then never land before the loop. The latency maths and bounds M818 - Warp Chain Abort Test Flake set stay unchanged.
    - Keep the whole-frame time-based case for the other stages.
  - verify: `--repeat-test WarpChainAbortLatency:30` on release and debug at parallel 8, zero FAILED lines.
  - size: M

**Phase 906.2 gate:** P2.T1's repeats, or P2.T2's if it ran, with zero FAILED lines.

## Phase 906.3: NatronUtility suites near the ctest timeout

- [ ] M906.P3.T1 — Build the Wavefront kernels once per device, not once per renderer
  - files: `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` (constructor ~4072, the nine `gpu::GpuKernel::create` calls ~4096-4142, the `pipelines` member ~697-701), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` (~267, `new WavefrontGpu(...)`), `Engine/Gpu/GpuKernel.h` (`create(..., VkPipelineCache)` ~131), `Engine/Gpu/GpuPipelineCache.h`, `Engine/Gpu/GpuRuntime.cpp` (~474)
  - approach:
    - Evidence: in M826's gate 49401410152, `NatronUtilityRasterPart3`'s first cases took 111, 30, 27 and 39 s under 4-way load. The watchdog caught `AFirstRasterFrameWithShadowsOrBouncesTracesAsRayMode` in lavapipe's `lvp_CreateComputePipelines` → `nir_opt_loop_unroll` from `WavefrontGpu::WavefrontGpu`.
    - Every `WavefrontGpu` builds its compute kernels with `VK_NULL_HANDLE` as pipeline cache, so each new renderer recompiles them. That costs users too: each new render delegate pays it on first frame.
    - Keep the built kernels per device, shared by every `WavefrontGpu` on it. Use the runtime's existing `GpuPipelineCache`, extending it with a keyed store for prebuilt `GpuKernelDesc` kernels if `get()` only takes GLSL source. Or pass a process-wide `VkPipelineCache` to `create`.
    - Kernels must not outlive the device (`GpuPipelineCache`'s contract).
    - Record the per-case times before and after.
  - verify: a new gtest case in `Tests/Scene/NatronUtilityRaster_Test.cpp` makes two GPU-backend renderers on one device. It asserts the second one's construction triggers no compute compile, through the cache's `Stats` or a counter. It uses `INSTANTIATE_TEST_CASE_P` only if parameterised; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`. Part3 and Part4 serial times drop, measured in a fast gate's ctest log.
  - size: L

- [ ] M906.P3.T2 — Give the NatronUtility suites the timeout the project's rule gives them
  - files: `Tests/SuiteProperties.cmake` (`_natron_long_suite_timeouts` ~32-70 and its "three times the slower ... run" rule; `Backends/NatronUtilityReflect 900` is the precedent), possibly `Tests/Scene/NatronUtilityRaster_Test.cpp` (`NatronUtilityRasterPart3/Part4` fixtures ~937-938)
  - approach:
    - After P3.T1, read the serial release and debug times of Part3, Part4 and `NatronUtilityAovFilm` from a fast gate and a debug repeat.
    - **Any suite whose slower serial time × 3 exceeds 300 s:** apply the file's documented rule, either an entry with a comment giving the measured times, or a split of the fixture into another `PartN` so that each part stays under 100 s serial.
    - Prefer the split where a natural seam exists: Part4's fused-pass cases ~3185-3455 vs its submission cases ~1871-2429.
    - Do not add RUN_SERIAL. Record the numbers in Decisions.
  - verify: two full fast gates (`build.sh --tests`, 4-way ctest) show none of the three suites failing or retried (`test.sh`'s retried-case summary from M877 - Ctest Flake Retry lists none of them).
  - size: M

**Phase 906.3 gate:** P3.T1's new case green, and two full fast gates with no NatronUtilityRaster or AovFilm retry.

## Phase 906.4: NatronUtilityCancelLatency

- [ ] M906.P4.T1 — Read the RasterFilm failure and the timeouts
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (fixture ~769, TEST_P ~813 and ~825, instantiation ~835 (index 4 is RasterFilm), `checkCancelLatency` ~526-600, `kCancelBound` 500 ms ~116, the warm render ~529-540)
  - approach:
    - Pull the Test job log of PR #635's run 48392043841 (`gh run view --log` / `gh api .../jobs/<id>/logs`). Find the failing assertion of `AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4`: was it a stop over 500 ms, or something else in its 68 s?
    - Find the per-case times of the suite in that run (279 s, then a 300 s timeout) and in the serial re-runs (131 s, 140 s).
    - Then run `--repeat-test NatronUtilityCancelLatency:30` on release at parallel 3 (the most the runner survived in M835) with `NATRON_TEST_PROBE=1`.
    - Record in Decisions: the assertion, the worst stop per backend, and how much of the suite time is the per-case warm compile P3.T1 removes.
  - verify: Decisions names the RasterFilm failure's assertion and the repeat's FAILED count.
  - size: M

- [ ] M906.P4.T2 — Fix what P4.T1 found
  - files: as P4.T1 names: the raster backend's stop path in `Engine/Nodes/Scene/Utility/` (find it from `UtilityRenderParam::stop` in `UtilityRenderDelegate.cpp`), or `Tests/SuiteProperties.cmake`
  - approach:
    - **A stop over 500 ms on RasterFilm:** find the unchecked span, as M835.P2 did for Embree, and add a stop check per chunk of work, never per element.
    - **Only the suite's wall time:** after P3.T1's kernel sharing, apply the 3 × serial rule as P3.T2 does.
    - Never raise `kCancelBound`. If the unchecked span is one indivisible library call, stop and put the trade-off to the user (M835's recorded rule, user 2026-12-07).
  - verify: `--repeat-test NatronUtilityCancelLatency:30` on release at parallel 3 and on debug at parallel 3, zero FAILED lines and the worst printed stop under half the bound. Two full fast gates show no CancelLatency retry.
  - size: M

**Phase 906.4 gate:** the P4.T2 repeats, zero FAILED lines.

## Phase 906.5: USDRenderViewerRefineTest

- [ ] M906.P5.T1 — Check the refine suite on main, with M835's Cycles wait in place
  - files: `Tests/Scene/USDRender_Test.cpp` (`USDRenderViewerRefineTest` ~5013, `kRefineSamples` ~5016, `AViewerRequestTakesPartialPassesUntilTheFinalSamples` ~5187, `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass` ~5229, `AnEngineLostTwiceRendersTheFinalSamplesWithAWarning` ~5365, `FirstPassPlaybackShowsOneUncachedPassPerFrameAndTheStoppedFrameRefines` ~5617), `Engine/Nodes/Scene/HydraRenderImpl.cpp` (the Cycles "Rendering Done" wait M835.P8.T2 added, `checkCyclesFrame` ~664)
  - approach:
    - Run `--repeat-test USDRenderViewerRefine:30` on current main with `NATRON_TEST_PROBE=1` (the refine pass probe ~4013): on release at parallel 8, then on debug at parallel 8.
    - All 8 reports came from branches without 0332904be6.
    - The "57 of 64 through a Merge" form (runs 48484036067, 49362386837) fits M835's "converged before the last batch" race with a 7-sample last batch.
    - `FirstPassPlayback...` (run 50381729662) is a different case and may be a separate cause.
    - **If both runs show zero FAILED lines:** record and mark P5.T2 done as not needed.
    - **If any iteration fails:** keep its pass sequence in `.local/tmp/m906-p5-evidence/`.
  - verify: the two run ids and FAILED counts are in Decisions.
  - size: M

- [ ] M906.P5.T2 — Fix the refine race that remains
  - files: as P5.T1's evidence: the refine path in `HydraRenderImpl.cpp` (~3700-4013) or `Tests/Scene/USDRender_Test.cpp`
  - approach:
    - Only if P5.T1 reproduced. From the logged pass sequence, decide whether a pass is published final short of `kRefineSamples` (product: fix it and add a check that a pass reported final always carries the full samples), or the test waits on the wrong signal (test: wait on the final pass's completion).
    - Never relax the sample count, and never wait on a timeout.
  - verify: `--repeat-test USDRenderViewerRefine:30` on release and debug at parallel 8, zero FAILED lines.
  - size: L

**Phase 906.5 gate:** P5.T1's repeats, or P5.T2's if it ran, with zero FAILED lines.

## Phase 906.6: USDComponentThumbnail cancel race

- [ ] M906.P6.T1 — A knob change stops the in-flight thumbnail write before it renders again
  - files: `Engine/Nodes/Scene/USDComponentOutput.cpp` (`cancelThumbnailWrite` ~1710, its call from the knob handler ~928, `startThumbnailWrite` ~1726-1772, `writeThumbnail` ~1526 and its `thumbnailAborted()` checks ~1536-1649), `Tests/Scene/USDComponentThumbnail_Test.cpp` (`holdFirstRender` and the fault-hook render counter ~630, `settleThumbnailWrite` ~607, the test ~1245-1269)
  - approach:
    - The test holds the first render in the fault hook, changes the thumbnail frame, releases, and expects one render and no file. Three gates saw 2 renders (1267).
    - `cancelThumbnailWrite` only sets the job's abort flag. A step of `writeThumbnail` that passed its `thumbnailAborted()` check before the flag was set can start a second render.
    - Confirm which render call the second hook entry comes from: log the call site through the hook under `NATRON_TEST_PROBE`, in `--repeat-test USDComponentThumbnail:50` at parallel 8.
    - Then make the abort take effect where it matters: check the flag inside the same lock or step that starts a render, or hand the render the job's abort so that it never starts once cancelled.
    - A knob change must never let a stale write render again: it wastes a render and can write a stale thumbnail.
    - Add a deterministic regression: a hook point that pauses the write between its abort check and its render call, while the test cancels in that window. It must fail before the fix. Bundled old gtest: no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - verify: the new case fails with the fix reverted (run id in the commit message). `--repeat-test USDComponentThumbnail:50` on release at parallel 8 and on debug at parallel 4, zero FAILED lines.
  - size: M

**Phase 906.6 gate:** the P6.T1 repeats, zero FAILED lines.

## Phase 906.7: Tests with two or three reports

- [ ] M906.P7.T1 — RenderIsolation under load
  - files: `Tests/RenderIsolation_Test.cpp` (`LoweringParallelRendersMidRenderFinishes` ~946, the condition waits ~359-394, the 60 s render deadline ~434, the 40-round loop with its 5-minute budget ~1052-1060)
  - approach:
    - Pull the failing case and message from runs 49316535667 (M776 gate B, shard 2) and the M548 g5 and M570 gate 4 runs (see Evidence).
    - Repeat `--repeat-test RenderIsolation:30` at parallel 8 with probes on.
    - Find the wait that misses: a render that does not finish within 60 s after the cap is lowered is a scheduler bug. Fix the product with a regression test. A deadline that is only too short for load is changed to wait on the event with a guard timeout far above it.
    - Record the cause in Decisions.
  - verify: `--repeat-test RenderIsolation:30` on release and debug at parallel 8, zero FAILED lines.
  - size: M

- [ ] M906.P7.T2 — GeoWrangleGpuTest retry failures
  - files: `Tests/Gpu/GeoWrangleGpu_Test.cpp`
  - approach:
    - The suite has no wall-clock bound, sleep or timeout, so a retry-green failure is either a suite timeout or a real nondeterminism.
    - Read the failing case and message from runs 49343956030, 49612931227 and 49654802733. Repeat `--repeat-test GeoWrangleGpu:30` at parallel 8.
    - **A suite timeout:** apply the SuiteProperties 3 × serial rule.
    - **A wrong value:** find the race (a GPU readback before the submission's fence, shared buffer reuse across cases) and fix it.
    - Record in Decisions.
  - verify: `--repeat-test GeoWrangleGpu:30` at parallel 8 on release, zero FAILED lines.
  - size: M

- [ ] M906.P7.T3 — ParticleSolverGpuGraphTest suite time under load
  - files: `Tests/Native/ParticleSolverGpu_Test.cpp` (`ParticleSolverGpuGraphTest` ~2103), `Tests/SuiteProperties.cmake`
  - approach:
    - It timed out at 300 s under 4-way load (F25 gate 49625592939, PR #635 run 48392043841 attempt 2), and ran 87 s serial.
    - Find where the time goes from a fast gate's per-case times. If kernel compiles dominate, check whether P3.T1's per-device kernel sharing applies to its kernels too, and use it.
    - Then apply the 3 × serial rule, or split the fixture.
  - verify: two full fast gates show no ParticleSolverGpuGraphTest retry or timeout; its serial time is recorded in Decisions.
  - size: M

- [ ] M906.P7.T4 — USDRenderMoonRayLooksTest timeout and the mcrt crash
  - files: `Tests/Scene/USDRenderMoonRayLooks_Test.cpp` (`GoldenProcedurals` ~161), `Tests/SuiteProperties.cmake` (~172, `NATRON_TEST_REQUIRE_MOONRAY=1`; no long timeout today)
  - approach:
    - **Timeout:** the suite hit the 300 s ctest timeout in M835's PR CI 50219104172 (debug). A golden took 228 s once (M678's repeat 50379153183). Measure the suite's serial release and debug times and apply the 3 × serial rule.
    - **Crash:** the separate crash ("mcrt exited due to signal 11" after a `clientSocketError`, M859 gate 49236266224, shard 2) was seen once. Make it diagnosable: when a MoonRay session ends with mcrt killed by a signal, the test prints the session's notices and the mcrt log tail. Check whether the Arras/mcrt core is kept in the gate's artifacts; if not, enable a core dump for mcrt in the test environment so a recurrence yields a stack.
    - Do not chase the crash further without a second occurrence.
  - verify: a debug fast gate shows the suite under its new timeout with margin; Decisions records the serial times and where a future mcrt core would land.
  - size: M

- [ ] M906.P7.T5 — Confirm M846 ended the USDRenderRefine engine-lost flake
  - files: `Tests/Scene/USDRenderRefine_Test.cpp` (`MoonRayRefinesUpToTheSettingsSamples` ~456, `TearDown` ~276-280 calling `HydraRender::forget(this)`)
  - approach:
    - Three reports, 2026-12-14 and 2026-12-16 (runs 49392396971, 49420331993, 49691748164), predate or race M846 - USDRender Refine Stale Owner Fix's merge (e4365416b5, 2026-12-16 00:32).
    - Run `--repeat-test USDRenderRefine:30` on release at parallel 8.
    - **Zero failures:** record it.
    - **Any failure:** file it to the inbox with its log as a new cause, and do not fix it here.
  - verify: the run id and FAILED count are in Decisions.
  - size: M

**Phase 906.7 gate:** each task's repeat or gates as listed, zero FAILED lines.

## Phase 906.8: M835 negative-control runs (low priority)

- [ ] M906.P8.T1 — Run the negative controls M835's review asked for
  - files: `Tests/Scene/NatronUtilityLights_Test.cpp` (`RaysThatMissShowTheDomeBesideGeometry`, `whiteSphere` radius parameter), `Tests/RotoPaintDirectComposite_Test.cpp`, `tools/ci/local/test.sh` (the `ctest-logs/stall-shard<N>/` capture M835.P7.T1 added)
  - approach: each control is a temporary, uncommitted edit on a scratch branch, gated, expected to fail, with the result recorded. Run them in one gate where possible.
    - `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` with the ball removed from the stage, and again with radius 1: the test must fail in both.
    - A temporary 20-minute `std::this_thread::sleep_for` in one `RotoPaintDirectCompositeTest` case: the suite must fail with that case named, and its stacks must land in the uploaded `ctest-logs/stall-shard<N>/`.
    - Low priority. The checks fail by construction, and `TestWatchdogTest` covers the dump's timing.
  - verify: Decisions records the three run ids, each failing as expected, with the stall-log artifact path for the third. Nothing from the scratch branch is merged.
  - size: M

**Phase 906.8 gate:** the three expected failures recorded.

**Verification gate:**
- Every phase gate is met, counted in FAILED lines or "passed X of Y", never PASSED.
- `USDRenderMoonRayDeepTest:30` (abort cases filtered) shows zero FAILED on release at parallel 8 and on debug at parallel 6.
- Two consecutive full fast gates (`build.sh --tests`) list none of this milestone's tests in `test.sh`'s retried-case summary.
- PR CI (debug, release) is green.

## Evidence

Every inbox report filed against these tests, by run id. "retry" means it passed the ctest retry; "both" means it failed the run and the retry. Inbox line ranges are those of `PLAN/INBOX.md` on 2026-12-18 (O = the owned/pending block near the top of the file).

**USDRenderMoonRayDeepTest, fog tolerance family** (abort cases excluded, see Out):
- `OpacityOnlyGivesFogTheCoverageOfFull`:
  - PR #652 CI 48456722640 (a8a3c5f848): 0.0579 at 9,5 (:3391), retry (L186).
  - M862 gate 48458643631 (ee710292d0): 0.0457 at 20,19, retry (L188).
  - M547 gate 49229751942: once, retry (L258).
  - M859 debug gate 49236407784: both, 0.0587 at 10,19, then 0.0580 at 11,26 (ctest-shard1.log 2376, 330391) (L258).
  - M826 gate 49362386837 (34e62deeb1): 0.117 at 9,20, retry (L342).
  - M734 gate on 15d8928edf: both, 0.1166 (L337).
  - M482 gate on 96c668cd03: failed on retry (O L400).
  - M410 gate 49599830089 (facaa80e55): both, 0.059 at 15,15 (L448).
  - M867 gate 49714906260 (a0b6ba398e): both (L501).
  - M822 gate 49725043957 (25abfe0e62): both (L505).
  - M366 run 49940532277: both; ×12 repeat 49958915223 passed it 12/12 (L582).
  - M857 gate 49952618548: repeat iteration, 0.117872 (L76).
  - M875 PR CI 50059964060, debug (L42).
  - M289 gate 1 50085967287: retry (L37).
  - M852 PR CI 50372437503 (fbd3aab759, main 2c2bd159d6 merged): both (:3561) (L760).
- `VolumeCompressionResMergesFogSamples`:
  - M852 gate 48484036067 (74dc20013a), shard 1 (L208).
  - M734 gate on 15d8928edf: both (L337).
  - M482 gate on c7ad88725d (O L393).
  - M410 gate 49631375167 (e68c7b3a0f): retry (L468).
  - M369 gate 49656740682 (98e2147bee): both (L485).
  - M836 PR CI 49943820036: 0.125 against 0.01 (~3532), retry (L72).
  - M875 gate 50035071323: retry (L51).
  - M289 gate 1 50085967287: retry (L37).
  - M515 gate 8 on 346588155f: both (L635).
- `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`:
  - M776 gate C 49323580741 (f26fb320b5): both, worstDeep 0.0807 against 1.5×repeatDeep+2e-3 = 0.0231 (L288).
  - M776 re-gate 49335287459 (7721deb93f): both, the identical 0.0807453; gates A and B on the same base passed (L295).
  - M410 gate 49612931227 (19ae0803fc): both (L456).
  - M875 gate 50035071323: retry (L51).
  - M875 PR CI 50059964060, debug (L42).
  - M566 gate 5 on a8161cfa8c: both (L624).
  - M308 gate 5 50366898993 (3e8828033e): both (O L6).
  - M678 repeat 50379153183: the same 0.0807 (M678 Decisions, 2026-12-18).
- `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender`:
  - M777 PR CI 49538740955 (PR #664, fda19b05fd): both, rmse 0.00142882 against 6e-4 (:3750) (O L430-434).
  - M363 gate 15 50038311954: failed on the retry of HeldOut… below (O L46).
  - M289 gate 3 50117267996: retry (L35).
  - M289 gate 4 50136106357: retry (L33).
  - M852 gate 50354766156 (a768647251, main 699d5ad04f merged): both (O L701).
- `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog`:
  - M363 gate 15 50038311954: 3.3 s, then the retry failed Flattens… (O L46).
  - M491 gate 1 50039434306: the same test, retry (O L46).
- Suite only, case not recorded:
  - M852 gate 49216251270 (f08761c2f9), shard 1 (L242).
  - M547 gate 49229751942: retry (L250).
  - M548 g2 49291897870 (ed424e6d83), shard 1: retry (L278).
  - M548 g6 49331553520 (de8002ed05): both, release (L292).
  - M548 gate 49359201667 (bf25803577): retry (L326).
  - M777 g3 49367538927, openmoonray pin 0e88b18: retry (L333).
  - F35 ship gate 49430526466 (756dd1efc2): retry (L398).
  - M878 gate 49544606585 (646e044847): retry (L436-446).
  - M323 fast gate 49827902844 (27934a874b), shard 2: retry (L542).
  - M323 gate 49849776230 (6bfe42f7ce), shard 2: retry (L552).
  - M363 gate 49855347701, shard 2: retry (L99).
  - M366 gate 49921733739 (2b2d3d0514): retry; the output had "Message Dispatcher exiting: socket was disconnected" (L576-586).
  - M515 gate 7 on 26cfdfdba2: retry (L618).
  - M678 gate 50362571387, shard 2: retry (O L727).
  - M717 gate 50369896305, shard 2: retry (O L727).
- Related: M290 gate 49972854380. After a reaped 4096-sample session, the next render took 40.8 s with "3451 passes" although `pixelSamples(2)` was set (`ctest-shard1.log` ~2103-2117) (L61-67).

**WarpChainAbortLatencyTest.RotoReturnsPromptlyAfterAnAbort.** "Roto never reached RotoFeatherRows", `probe->units == 0` at the old :641. Every SHA checked lacks 0332904be6.
- M862 gate 48478350326 (c0023a3f27): both (L193). Earlier in M835: F24 47686442809, M445 48112128879.
- M547 gate 49221137005: retry (L246).
- M547 g10 on 3b7915cd75: retry (L263).
- M845 run 49269360550 (64556ea9fa): retry (L270).
- M845 run 49343117948 (0756ae356b) (L299).
- M482 gate on 96c668cd03: retry (O L400).
- F11 ship gate: retry (O L509).
- M570 gate 4 on 9dd3a575a1: retry (L618).
- M491 gate 3 50186214249: retry (O L27).
- M201 gate 4 50320804814: retry (O L15).
- M201 gate 6 50373192833 (3484ac2880): retry (O L3).

**NatronUtilityRasterPart3 / Part4 / NatronUtilityAovFilm.**
- Part4 and AovFilm: 300 s timeout in M545 gate 48319779093 (L173).
- AovFilm and CancelLatency: 300 s timeout in F26 gate 48168001386 (L173).
- Part4: 300 s timeout in F26 sync gate 48342902955 (L173).
- Part4: 300 s timeout in parallel and 106 s alone in M862 gate 48458643631 (L188).
- Part4: timeout, retry, in M547 gate 49221137005 (L246).
- Part4: timeout, retry, in M859 debug gate 49236407784 (L258).
- Part4 `FusedPassesShadedSeveralToABatchDrawWhatOneToABatchDraws`: 72 s with a watchdog stall dump in M290 gate 49972854380; `FusedShadingDrawsWhatTheUnfusedStagesDraw` took 49.7 s in the same shard (L61-67).
- Part3: 300 s timeout in M826 final gate 49401410152 (1b406a1f87), shard 2. The cases took 111/30/27/39 s and the watchdog caught it in the lavapipe Wavefront compile; serial 49.75 s (L387).
- Part4: retry in M482 gate on 96c668cd03 (O L400).
- Part4: retry in M878 release gate 49617397065 (L460).
- Part3: retry in M369 gate 49691748164 (d352cd6c8f) (L493).
- Part3: retry in M875 gate 3 50022853394 (L51).
- Part4: retry in M289 gate 1 50085967287 (L37).
- Part4: retry in M515 gate 6 (L618).
- Part3 and Part4: retry in M201 gate 6 50373192833 (O L3).

**Backends/NatronUtilityCancelLatency.**
- F26 gate 48168001386: 300 s timeout (L173).
- F26 PR #635 CI 48392043841 (c4a5ed45b8) (L173, L184):
  - `AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` (RasterFilm, 68 s) failed;
  - attempt 1 failed at 279 s, attempt 2 timed out at 300 s;
  - the serial re-runs passed in 131 s and 140 s.
- M852 gate 48484036067: timeout, shard 2 (L208).
- M783 PR CI 49462813286 (6b64c7eba6): retry (L163).
- M834 PR CI 49967211393: one-off timeout, retry (L72).

**USDRenderViewerRefineTest.** Every SHA checked lacks 0332904be6.
- `AViewerRequestThroughAMergeRefinesAndCachesOnlyTheFinalPass`:
  - M852 gate 48484036067 (74dc20013a): both, 57 of 64 samples (:4863) (L214).
  - M826 gate 49362386837: 57 of 64 (:4829), retry (L342).
- M776 re-gate 49335287459: suite, retry (L295).
- M323 gate 49849776230, shard 1: suite, retry (L552).
- M875 PR CI 50059964060: `AnEngineLostTwiceRendersTheFinalSamplesWithAWarning` (L42).
- M201 gate 4 50320804814: `AViewerRequestTakesPartialPassesUntilTheFinalSamples`, retry (O L15).
- F45 hang-fix gate 50373389041 (abb11c3d8c), shard 1: `AViewerRequestTakesPartialPasses…`, both (L768-771).
- M879 gate 50381729662 (1c1bfc5b71), shard 1: `AViewerRequestTakesPartialPasses…`, then on the retry `FirstPassPlaybackShowsOneUncachedPassPerFrameAndTheStoppedFrameRefines` (O L752).

**USDComponentThumbnailTest.**
- M734 gate on 2eca939661, shard 2: retry (L328).
- M467 gate 49486800093 (c7d8f277d7): `AKnobChangeCancelsTheWriteThumbnailInFlight`, 2 renders against 1 (:1267), retry (L421).
- M878 gate 49544606585: failed twice; it was listed among M878's own fixes, so it may not be this race (L436-446).
- M515 gate on 1a4f27ad0e: `AKnobChange…`, retry (L618).

**RenderIsolation.**
- M776 gate B 49316535667 (f8ca556563), shard 2: retry (L281).
- M548 g5 on 77cf52baa0, shard 2: retry (L285).
- M570 gate 4 on 9dd3a575a1: `LoweringParallelRendersMidRenderFinishes`, retry (L618).

**GeoWrangleGpuTest.**
- M548 release gate 49343956030 (0f1437d142), shard 1: retry (L303).
- M410 gate 49612931227: retry (L456).
- M878 release gate 49654802733 (78953d27cc): retry (L489).

**ParticleSolverGpuGraphTest.**
- F25 gate 49625592939, shard 1: retry (L151).
- PR #635 CI 48392043841 attempt 2: 300 s timeout; 87 s on the serial re-run (L182).

**USDRenderMoonRayLooksTest.**
- M859 gate 49236266224, shard 2: `GoldenProcedurals`, "mcrt exited due to signal 11", retry (L254).
- M835 PR CI 50219104172 (bbc8741421), debug: 300 s timeout, retry (L627-633).

**USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples.**
- M845 run 49392396971 (adec3cfeb0): both, `engineLost` true (:229) (L351).
- F35 ship gate 49420331993 (91ce824768): retry (L391).
- M369 gate 49691748164: suite, retry (L493).

**Watch only** (single report, or not on main):
- `GeoSpreadsheetOrderTest`: M515 gate 6, retry (L618).
- `USDRenderNodeTest`: M878 release gate 49617397065, retry (L460).
- `USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer`: M579 gate 3, retry (O L675-679).
- `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17`: M145 gate 49657158811 (167a1a5464), shard 2, retry (L477).
- `PhotoFilterPerf.Query100kUnder200ms`: M861 gates 48320354000 and 48343612350 (554 ms against 200); M862 gate 48458643631 (678.3 ms against 500) (L169, L188). F45 branch only.
- `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync`: M845 run 49202647171 (4f5e7d955c), 3410 ms against 3000 (:7941) (L222). F11 branch only.
- `USDTexturePaintTest`: M878 debug gate 49684829971 (78953d27cc), retry (L497). F11 branch only.

## Decisions

- 2026-12-18 — **Ordering:** the WarpChain and ViewerRefine phases start with a repeat on main, because every report of those two families came from a branch whose head does not contain M835's squash merge 0332904be6, which already carries a fix for each. Planner, from `git merge-base --is-ancestor` on the recorded SHAs.
