# M906 - Gate Flakes Round 2

Successor to M835 - Gate Flakes And Weak Checks (done, squash-merged 2026-12-18 as 0332904be6). Since M835 was planned, the inbox has collected about 90 flake reports from remote gates and PR CI on branches that do not touch the failing code. Most are retry-green, but a growing share fail the ctest retry as well and block gates outright. This milestone takes them one recurring test family at a time, roughly by report count:
- the MoonRay deep fog tolerance family (about 47 reports), since moved to M958 - MoonRay Deep Fog Test Flakes (user, 2026-12-20);
- `WarpChainAbortLatencyTest` (11);
- the NatronUtilityRaster suites (14);
- `USDRenderViewerRefineTest` (8);
- `Backends/NatronUtilityCancelLatency` (5);
- `USDComponentThumbnailTest` (4);
- the tests with two or three reports.

Each phase works from the recorded evidence (run ids, failure lines, the numbers in the failure messages) to a root cause, then fixes the product or, where the test measures the wrong thing, the check. A tolerance or timeout moves only when the diagnosis shows the bound itself is wrong, and the reason is recorded in `## Phase 906.11: SceneGizmoDragTest

- [x] M906.P11.T1 — SceneGizmoDragTest's handle hit test misses under load
  - files: `Tests/SceneGizmo_Test.cpp` (`DraggingAnArrowSetsTranslateAsOneUndoableEdit`, ~786), the transform-handle hit test in the scene viewport renderer (`hitTestTransformHandles`)
  - approach:
    - Three retry-only reports: M484 PR CI 51096335477 (debug, 711 ms), M887 PR CI 51221048147, and main debug run 51289847183 (shard 1, 728 ms): `hitTestTransformHandles(press + 0.5)` returned -1 where the translate arrow was expected, under "QOpenGLWidget is not supported on this platform" (no GL; the renderer is driven directly). Passes on retry in about 1.4 s.
    - Find what the hit test depends on that can be stale when the test asks: the handle layout computed from a camera/viewport size, a pending stage sync, or a draw that had not run. A product race (the hit test answering from a layout older than the last edit) is fixed in the product with a regression test; a test that asks before its setup is applied waits on that event.
    - Record the cause in Decisions.
  - verify: `--repeat-test SceneGizmoDragTest:50` on debug at parallel 8, zero FAILED lines.
  - size: M

**Phase 906.11 gate:** P11.T1's repeat with zero FAILED lines.

## Decisions`. A last, low-priority phase runs the negative-control gates M835's review asked for. `## Evidence` lists every report by run id so none is lost.

Two families were already fixed on main by M835, after most of their reports were filed:
- **WarpChain:** the "Roto never reached RotoFeatherRows" retry is in `measure()`.
- **ViewerRefine:** Cycles' early "converged" is now held for "Rendering Done" in `HydraRenderImpl.cpp`.

Every WarpChain and ViewerRefine report below comes from a branch whose head does not contain 0332904be6 (checked with `git merge-base --is-ancestor` where the SHA was recorded). So those two phases start by checking main before diagnosing anything.

## Scope

**In:**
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
  - `USDRenderNodeTest`'s progressive GPU cases (about ten reports by 2026-12-23);
  - `USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples`, verify-only, since M846 - USDRender Refine Stale Owner Fix landed after its reports.
- GUI script timing flakes (Phase 906.10): `m709_unthreaded_viewer_close.py`'s float timing, `m224_brush_strokes.py`'s eraser phase, `scene_projection_delegates.py`'s Cycles lens check and `usd_lightlink.py`'s Add After race.
- The M835 negative-control gate runs (inbox 2026-12-18, low priority).

**Out:**
- The MoonRay deep fog family (`USDRenderMoonRayDeepTest`'s five fog tests): M958 - MoonRay Deep Fog Test Flakes, split out on 2026-12-20 (user).
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond`. MoonRay's uncancellable first pass belongs to M908 - MoonRay First Pass Blocks Cancel. Their reports are not in `## Evidence`.
- `PhotoFilterPerf.Query100kUnder200ms`: `Tests/PhotoFilter_Test.cpp` is not on main, only on `feature/f45-photo-library` and its milestones. Owner: F45 - Photo Library (inbox L169-171, L188-191).
- `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync` and `USDTexturePaintTest`: `Tests/Scene/USDTexturePaint_Test.cpp` is not on main. Owner: F11 - Texture Painting / M879 - Texture Painting UAT Round 2 (inbox L222-224, L497-499).
- Single-report flakes. They stay listed under `## Evidence` to watch, and are not worked here:
  - `GeoSpreadsheetOrderTest`;
  - `USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer`;
  - `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17`.
- MoonRay render-never-completes hangs: M678 - MoonRay Hang And SceneWorker Threads.
- GUI script failures that are not timing flakes (M907 - Main GUI Script Failures). The four timing flakes of Phase 906.10 are in; m709's float timing was M845's (done) and is back here because it recurs.
- Test cases that are not on main (`OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` and `USDRenderCyclesProjectionTest.Project3DUndoesTheLens` are on the F34 - Scene Lens Distortion branch; `Tests/gui/usd_lightlink.py` is on M567 - USD Light Linking's branch until it merges). Their reports are listed under Watch only.
- Raising a cancel-latency bound: renders cancel fast.
- The MoonRay deep fog family after M958 - MoonRay Deep Fog Test Flakes merged: a watch block only (see Evidence). A report from a branch that contains 5f4888601b is new evidence and goes to M958's owner.

**Edge cases:**
- **Load:** a flake that only shows on a loaded runner is reproduced under load (`--repeat-parallel` above the core count). A pass on an idle box proves nothing.
- **Counting:** count `FAILED` lines or `test.sh`'s "passed X of Y" line, never PASSED lines. A failing iteration still prints PASSED for its other cases.
- **Repeats stop early:** the repeat tool repeats a whole suite and stops at the first failure. `USDRenderMoonRayDeepTest` repeats must filter out the two first-pass abort cases (as M678's repeat gate did), or they end the run at iteration 1.
- **Runner dependence:** several MoonRay deep failures returned the identical number on different branches (worstDeep 0.0807453 in runs 49323580741 and 49335287459, and again in M678's repeat 50379153183). Gates A and B on the same base passed. A result that varies by runner and not by branch is checked for runner properties: CPU model and ISA, core count, the MoonRay ISPC target.
- **Debug:** debug is slower and defines NDEBUG. Bounds written in samples or counts hold there; bounds in milliseconds may not.

**Assumptions:**
- `build.sh --tests --repeat-test <Suite>:<n> --repeat-parallel <k>` with `--repeat-env NATRON_TEST_PROBE=1` (added by M835) is how every repeat in this file runs. Repeats are remote (`qrun.sh` without `--slot`).
- The MoonRay renders in these tests are seeded, so two renders of one scene with one sample count give the same pixels. M958 - MoonRay Deep Fog Test Flakes' Phase 958.1 confirms or refutes this first: many fixes below depend on it.

## Phase 906.1: MoonRay deep fog tolerance family

Moved to M958 - MoonRay Deep Fog Test Flakes (user, 2026-12-20): the suite now fails its ctest retry and blocks PR CI on unrelated branches, so it runs first as its own milestone.

- [ ] ~~M906.P1.T1 — Capture what each MoonRay deep render actually rendered~~ (moved 2026-12-20 to M958.P1.T1)
- [ ] ~~M906.P1.T2 — Name the cause of each deep failure mode~~ (moved 2026-12-20 to M958.P1.T2)
- [ ] ~~M906.P1.T3 — Fix the product cause T2 found~~ (moved 2026-12-20 to M958.P1.T3)
- [ ] ~~M906.P1.T4 — Make the remaining deep checks measure what they claim~~ (moved 2026-12-20 to M958.P1.T4)

## Phase 906.2: WarpChain Roto abort probe

- [x] M906.P2.T1 — Check the Roto abort flake on main, with M835's retry in place
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp` (`measure()` ~549-680, the attempt loop ~632-660, the `ASSERT_FALSE(outcome.finishedFirst || !reachedLoop)` ~665 and `ASSERT_GT(probe->units, 0)` ~670)
  - approach:
    - All 11 reports (see Evidence) failed at the old :641 on branches without 0332904be6, and so without M835.P1.T1's retry.
    - A twelfth report is a different case of the same suite: `STMapReturnsPromptlyAfterAnAbort` passed only on retry at 49.5 ms against a 48.9 ms limit (25% of 195 ms; F34 main-sync gate 51018419884, 7d530ee2ca) (D3 L48). Include it in the repeat, and read its `[latency]` lines for the margin: a limit of 25% of the unaborted time sits within runner noise at 195 ms. Record the worst printed stop per case. Never widen the bound; if the probe is the only thing too coarse, it takes P2.T2's event-based abort.
    - Run `--repeat-test WarpChainAbortLatency:30` on current main at `--repeat-parallel 8`, on release and then on debug.
    - **If both runs show zero FAILED lines:** record that in Decisions and mark P2.T2 done as not needed.
    - **If any iteration fails:** keep its log and its `[latency]` lines in `.local/tmp/m906-p2-evidence/`, with the attempt outcomes (finished first, aborted in setup, reached loop).
  - verify: the two repeat run ids and their FAILED counts are in Decisions, with the STMap case's worst stop.
  - size: M

- [x] M906.P2.T2 — Make the probe deterministic if the retry is not enough
  - files: `Tests/Native/WarpChainAbortLatency_Test.cpp`; `Engine/AbortPollHook.h` (`AbortPollHook::reached`); `Engine/RotoFeatherRaster.cpp` (~285-293)
  - approach:
    - Only if P2.T1 reproduced. Replace the time-based abort (`kAbortAtFraction * unabortedMs`) for the own-loop check with an event-based one: the probe hook signals when `RotoFeatherRows` is first reached, and the test aborts on that signal.
    - The abort can then never land before the loop. The latency maths and bounds M818 - Warp Chain Abort Test Flake set stay unchanged.
    - Keep the whole-frame time-based case for the other stages.
  - verify: `--repeat-test WarpChainAbortLatency:30` on release and debug at parallel 8, zero FAILED lines.
  - size: M

**Phase 906.2 gate:** P2.T1's repeats, or P2.T2's if it ran, with zero FAILED lines.

## Phase 906.3: NatronUtility suites near the ctest timeout

- [x] M906.P3.T1 — Build the Wavefront kernels once per device, not once per renderer
  - files: `Engine/Nodes/Scene/Utility/WavefrontGpu.cpp` (constructor ~4072, the nine `gpu::GpuKernel::create` calls ~4096-4142, the `pipelines` member ~697-701), `Engine/Nodes/Scene/Utility/UtilityRenderDelegate.cpp` (~267, `new WavefrontGpu(...)`), `Engine/Gpu/GpuKernel.h` (`create(..., VkPipelineCache)` ~131), `Engine/Gpu/GpuPipelineCache.h`, `Engine/Gpu/GpuRuntime.cpp` (~474)
  - approach:
    - Evidence: in M826's gate 49401410152, `NatronUtilityRasterPart3`'s first cases took 111, 30, 27 and 39 s under 4-way load. The watchdog caught `AFirstRasterFrameWithShadowsOrBouncesTracesAsRayMode` in lavapipe's `lvp_CreateComputePipelines` → `nir_opt_loop_unroll` from `WavefrontGpu::WavefrontGpu`.
    - Every `WavefrontGpu` builds its compute kernels with `VK_NULL_HANDLE` as pipeline cache, so each new renderer recompiles them. That costs users too: each new render delegate pays it on first frame.
    - Keep the built kernels per device, shared by every `WavefrontGpu` on it. Use the runtime's existing `GpuPipelineCache`, extending it with a keyed store for prebuilt `GpuKernelDesc` kernels if `get()` only takes GLSL source. Or pass a process-wide `VkPipelineCache` to `create`.
    - Kernels must not outlive the device (`GpuPipelineCache`'s contract).
    - Record the per-case times before and after.
  - verify: a new gtest case in `Tests/Scene/NatronUtilityRaster_Test.cpp` makes two GPU-backend renderers on one device. It asserts the second one's construction triggers no compute compile, through the cache's `Stats` or a counter. It uses `INSTANTIATE_TEST_CASE_P` only if parameterised; no `GTEST_SKIP`; no `ASSERT_TRUE(ptr)`. Part3 and Part4 serial times drop, measured in a fast gate's ctest log.
  - size: L

- [x] M906.P3.T2 — Give the NatronUtility suites the timeout the project's rule gives them
  - files: `Tests/SuiteProperties.cmake` (`_natron_long_suite_timeouts` ~32-70 and its "three times the slower ... run" rule; `Backends/NatronUtilityReflect 900` is the precedent), possibly `Tests/Scene/NatronUtilityRaster_Test.cpp` (`NatronUtilityRasterPart3/Part4` fixtures ~937-938)
  - approach:
    - After P3.T1, read the serial release and debug times of Part3, Part4 and `NatronUtilityAovFilm` from a fast gate and a debug repeat.
    - **Any suite whose slower serial time × 3 exceeds 300 s:** apply the file's documented rule, either an entry with a comment giving the measured times, or a split of the fixture into another `PartN` so that each part stays under 100 s serial.
    - Prefer the split where a natural seam exists: Part4's fused-pass cases ~3185-3455 vs its submission cases ~1871-2429.
    - Do not add RUN_SERIAL. Record the numbers in Decisions.
  - verify: two full fast gates (`build.sh --tests`, 4-way ctest) show none of the three suites failing or retried (`test.sh`'s retried-case summary from M877 - Ctest Flake Retry lists none of them).
  - size: M

- [x] M906.P3.T3 — Suites newly at the ctest timeout
  - files: `Tests/SuiteProperties.cmake` (`_natron_long_suite_timeouts`), `Tests/Scene/NatronUtilityLights_Test.cpp`, and the test files of `Backends/NatronUtilityDeep`, `Backends/NatronUtilityProjection`, `Rows/EdgePolicyMatrixTest` and `CardProject25DGpuTest` (find them from the suite names)
  - approach:
    - Each timed out at 300 s and passed on retry, in fast gates and debug PR CI (see Evidence, "Suites newly near the 300 s timeout"). `Rows/EdgePolicyMatrixTest` also passed only on retry without a recorded timeout (D3 L48, L68), so read its failing assertion from one of those runs before applying the timeout rule. `CardProject25DGpuTest` gained scene-lens GPU cases in M499 - Scene Lens In Projection Nodes; check whether they pushed it near the limit.
    - After P3.T1's kernel sharing, read each suite's serial release and debug times from a fast gate and a debug repeat. Apply the 3 × serial rule as P3.T2 does, or split the fixture where a natural seam exists. Do not add RUN_SERIAL. Record the numbers in Decisions.
  - verify: two full fast gates and one debug PR CI run show none of these suites failing or retried.
  - size: M

**Phase 906.3 gate:** P3.T1's new case green, and two full fast gates with no NatronUtilityRaster or AovFilm retry.

## Phase 906.4: NatronUtilityCancelLatency

- [x] M906.P4.T1 — Read the RasterFilm failure and the timeouts
  - files: `Tests/Scene/NatronUtilityCancel_Test.cpp` (fixture ~769, TEST_P ~813 and ~825, instantiation ~835 (index 4 is RasterFilm), `checkCancelLatency` ~526-600, `kCancelBound` 500 ms ~116, the warm render ~529-540)
  - approach:
    - Pull the Test job log of PR #635's run 48392043841 (`gh run view --log` / `gh api .../jobs/<id>/logs`). Find the failing assertion of `AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4`: was it a stop over 500 ms, or something else in its 68 s?
    - Find the per-case times of the suite in that run (279 s, then a 300 s timeout) and in the serial re-runs (131 s, 140 s).
    - Then run `--repeat-test NatronUtilityCancelLatency:30` on release at parallel 3 (the most the runner survived in M835) with `NATRON_TEST_PROBE=1`.
    - Record in Decisions: the assertion, the worst stop per backend, and how much of the suite time is the per-case warm compile P3.T1 removes.
  - verify: Decisions names the RasterFilm failure's assertion and the repeat's FAILED count.
  - size: M

- [x] M906.P4.T2 — Fix what P4.T1 found
  - files: as P4.T1 names: the raster backend's stop path in `Engine/Nodes/Scene/Utility/` (find it from `UtilityRenderParam::stop` in `UtilityRenderDelegate.cpp`), or `Tests/SuiteProperties.cmake`
  - approach:
    - **A stop over 500 ms on RasterFilm:** find the unchecked span, as M835.P2 did for Embree, and add a stop check per chunk of work, never per element.
    - **Only the suite's wall time:** after P3.T1's kernel sharing, apply the 3 × serial rule as P3.T2 does.
    - Never raise `kCancelBound`. If the unchecked span is one indivisible library call, stop and put the trade-off to the user (M835's recorded rule, user 2026-12-07).
  - verify: `--repeat-test NatronUtilityCancelLatency:30` on release at parallel 3 and on debug at parallel 3, zero FAILED lines and the worst printed stop under half the bound. Two full fast gates show no CancelLatency retry.
  - size: M

**Phase 906.4 gate:** the P4.T2 repeats, zero FAILED lines.

## Phase 906.5: USDRenderViewerRefineTest

- [x] M906.P5.T1 — Check the refine suite on main, with M835's Cycles wait in place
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

- [x] M906.P5.T2 — (not needed) Fix the refine race that remains
  - files: as P5.T1's evidence: the refine path in `HydraRenderImpl.cpp` (~3700-4013) or `Tests/Scene/USDRender_Test.cpp`
  - approach:
    - Only if P5.T1 reproduced. From the logged pass sequence, decide whether a pass is published final short of `kRefineSamples` (product: fix it and add a check that a pass reported final always carries the full samples), or the test waits on the wrong signal (test: wait on the final pass's completion).
    - Never relax the sample count, and never wait on a timeout.
  - verify: `--repeat-test USDRenderViewerRefine:30` on release and debug at parallel 8, zero FAILED lines.
  - size: L

**Phase 906.5 gate:** P5.T1's repeats, or P5.T2's if it ran, with zero FAILED lines.

## Phase 906.6: USDComponentThumbnail cancel race

- [x] M906.P6.T1 — A knob change stops the in-flight thumbnail write before it renders again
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

- [x] M906.P7.T1 — RenderIsolation under load
  - files: `Tests/RenderIsolation_Test.cpp` (`LoweringParallelRendersMidRenderFinishes` ~946, the condition waits ~359-394, the 60 s render deadline ~434, the 40-round loop with its 5-minute budget ~1052-1060)
  - approach:
    - Pull the failing case and message from runs 49316535667 (M776 gate B, shard 2) and the M548 g5 and M570 gate 4 runs (see Evidence).
    - Repeat `--repeat-test RenderIsolation:30` at parallel 8 with probes on.
    - Find the wait that misses: a render that does not finish within 60 s after the cap is lowered is a scheduler bug. Fix the product with a regression test. A deadline that is only too short for load is changed to wait on the event with a guard timeout far above it.
    - Record the cause in Decisions.
  - verify: `--repeat-test RenderIsolation:30` on release and debug at parallel 8, zero FAILED lines.
  - size: M

- [x] M906.P7.T2 — GeoWrangleGpuTest retry failures
  - files: `Tests/Gpu/GeoWrangleGpu_Test.cpp`
  - approach:
    - The suite has no wall-clock bound, sleep or timeout, so a retry-green failure is either a suite timeout or a real nondeterminism.
    - Read the failing case and message from runs 49343956030, 49612931227 and 49654802733. Repeat `--repeat-test GeoWrangleGpu:30` at parallel 8.
    - **A suite timeout:** apply the SuiteProperties 3 × serial rule.
    - **A wrong value:** find the race (a GPU readback before the submission's fence, shared buffer reuse across cases) and fix it.
    - Record in Decisions.
  - verify: `--repeat-test GeoWrangleGpu:30` at parallel 8 on release, zero FAILED lines.
  - size: M

- [x] M906.P7.T3 — ParticleSolverGpuGraphTest suite time under load
  - files: `Tests/Native/ParticleSolverGpu_Test.cpp` (`ParticleSolverGpuGraphTest` ~2103), `Tests/SuiteProperties.cmake`
  - approach:
    - It timed out at 300 s under 4-way load (F25 gate 49625592939, PR #635 run 48392043841 attempt 2), and ran 87 s serial.
    - Find where the time goes from a fast gate's per-case times. If kernel compiles dominate, check whether P3.T1's per-device kernel sharing applies to its kernels too, and use it.
    - Then apply the 3 × serial rule, or split the fixture.
  - verify: two full fast gates show no ParticleSolverGpuGraphTest retry or timeout; its serial time is recorded in Decisions.
  - size: M

- [x] M906.P7.T4 — USDRenderMoonRayLooksTest timeout and the mcrt crash
  - files: `Tests/Scene/USDRenderMoonRayLooks_Test.cpp` (`GoldenProcedurals` ~161), `Tests/SuiteProperties.cmake` (~172, `NATRON_TEST_REQUIRE_MOONRAY=1`; no long timeout today)
  - approach:
    - **Timeout:** the suite hit the 300 s ctest timeout in M835's PR CI 50219104172 (debug). A golden took 228 s once (M678's repeat 50379153183). Measure the suite's serial release and debug times and apply the 3 × serial rule.
    - **Crash:** the separate crash ("mcrt exited due to signal 11" after a `clientSocketError`, M859 gate 49236266224, shard 2) was seen once. Make it diagnosable: when a MoonRay session ends with mcrt killed by a signal, the test prints the session's notices and the mcrt log tail. Check whether the Arras/mcrt core is kept in the gate's artifacts; if not, enable a core dump for mcrt in the test environment so a recurrence yields a stack.
    - Do not chase the crash further without a second occurrence.
  - verify: a debug fast gate shows the suite under its new timeout with margin; Decisions records the serial times and where a future mcrt core would land.
  - size: M

- [x] M906.P7.T5 — Confirm M846 ended the USDRenderRefine engine-lost flake
  - files: `Tests/Scene/USDRenderRefine_Test.cpp` (`MoonRayRefinesUpToTheSettingsSamples` ~456, `TearDown` ~276-280 calling `HydraRender::forget(this)`)
  - approach:
    - Three reports, 2026-12-14 and 2026-12-16 (runs 49392396971, 49420331993, 49691748164), predate or race M846 - USDRender Refine Stale Owner Fix's merge (e4365416b5, 2026-12-16 00:32).
    - Run `--repeat-test USDRenderRefine:30` on release at parallel 8.
    - **Zero failures:** record it.
    - **Any failure:** file it to the inbox with its log as a new cause, and do not fix it here.
  - verify: the run id and FAILED count are in Decisions.
  - size: M

- [x] M906.P7.T6 — USDRenderNodeTest under load
  - files: `Tests/Scene/USDRender_Test.cpp` (`USDRenderNodeTest`, `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory`)
  - approach:
    - Fourteen reports by 2026-12-23 (see Evidence), ten of them from the pyro lanes (M884 to M889, F35 - Pyro) and M565, on branches that touch no render code. In M897 - MoonRay In-Memory VDB Maps gate 4 the GPU-memory case took 90 s, and it passed one retry and failed another in the same session.
    - Repeat `--repeat-test USDRenderNode:30` at parallel 8 with probes on, and read the failing assertion. A real leak, or a release that races the progressive render, is a product bug: fix it, with a regression test. A wall-clock wait that is only too short under load waits on the event instead, with a guard timeout.
    - Record the cause in Decisions.
  - verify: `--repeat-test USDRenderNode:30` on release at parallel 8, zero FAILED lines.
  - size: M

**Phase 906.7 gate:** each task's repeat or gates as listed, zero FAILED lines.

## Phase 906.8: M835 negative-control runs (low priority)

- [x] M906.P8.T1 — Run the negative controls M835's review asked for
  - files: `Tests/Scene/NatronUtilityLights_Test.cpp` (`RaysThatMissShowTheDomeBesideGeometry`, `whiteSphere` radius parameter), `Tests/RotoPaintDirectComposite_Test.cpp`, `tools/ci/local/test.sh` (the `ctest-logs/stall-shard<N>/` capture M835.P7.T1 added)
  - approach: each control is a temporary, uncommitted edit on a scratch branch, gated, expected to fail, with the result recorded. Run them in one gate where possible.
    - `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` with the ball removed from the stage, and again with radius 1: the test must fail in both.
    - A temporary 20-minute `std::this_thread::sleep_for` in one `RotoPaintDirectCompositeTest` case: the suite must fail with that case named, and its stacks must land in the uploaded `ctest-logs/stall-shard<N>/`.
    - Low priority. The checks fail by construction, and `TestWatchdogTest` covers the dump's timing.
  - verify: Decisions records the three run ids, each failing as expected, with the stall-log artifact path for the third. Nothing from the scratch branch is merged.
  - size: M

**Phase 906.8 gate:** the three expected failures recorded.

## Phase 906.9: NatronUtilityGoldenTest.TexturedSubdivisionGpu

- [x] M906.P9.T1 — Find why TexturedSubdivisionGpu takes 120-157 s and fails under load
  - files: `Tests/Scene/NatronUtilityGolden_Test.cpp` (`TexturedSubdivisionGpu` ~548), `Tests/SuiteProperties.cmake`
  - approach:
    - Since 2026-12-18 the case (or the `NatronUtilityGoldenTest` suite) has failed after 120-157 s and passed on retry in fast gates and debug PR CI on branches that touch no utility-renderer code (see Evidence). The time points at an in-test wait or the suite timeout rather than a wrong image.
    - Pull the failing assertion from two runs (`gh api .../jobs/<id>/logs`). Repeat `--repeat-test NatronUtilityGolden:20` on release at parallel 8 and on debug at parallel 4 with `NATRON_TEST_PROBE=1`, and record per-case times.
    - Kernel compiles: P3.T1's per-device sharing applies. A wait with a fixed deadline: wait on the event, with a guard timeout. A long suite: apply the 3 × serial rule. A wrong image is a product bug: fix it, with a regression check.
    - Record the cause in Decisions.
  - verify: both repeats show zero FAILED lines, and two full fast gates show no NatronUtilityGoldenTest retry.
  - size: M

**Phase 906.9 gate:** P9.T1's repeats and gates, zero FAILED lines.

## Phase 906.10: GUI script flakes

Timing flakes of GUI scripts under Xvfb, seen in remote GUI gates on branches that do not touch the failing code. Each task reads the failing check, finds out whether the product or the script's wait is wrong, and verifies by repeated GUI runs. A wait is on an observable condition with the script's `POLL_TIMEOUT_S` as guard, never a longer sleep. A budget moves only if a measurement shows the product's own floor is above it.

- [x] M906.P10.T1 — m709: floatPane returns inside its 100 ms budget under gate load
  - files: `Tests/gui/m709_unthreaded_viewer_close.py` (`BUDGET_MS` ~42, `float_ms` ~201-203, the main-thread gap reporting ~105-107), the float path it times (`TabWidget::floatPane` in `Gui/`), the viewer overlay refresh timer that runs while the 3D view is shown
  - approach:
    - Three recorded reports with four failures (see Evidence, "GUI script flakes"): "[float] floatPane returns within 100 ms" at 108.7, 124.3, 135.5 and 122.1 ms, against passes at 40-81 ms and 93.7 ms on a rerun of the same build. The limit sits inside the noise of a loaded runner, and the failures come from F11 - Texture Painting's gates, where the 3D view is shown.
    - Find the main-thread work inside `floatPane`: capture the main thread's native stacks during the call (M836 - GUI Watchdog Native Stacks' watchdog stacks, or a timed `eu-stack`), and the script's own `natronMainGapsOver100`. A candidate in the reports is main's 100 ms overlay refresh timer firing while `floatPane` pumps events.
    - **Product work found (events pumped, a refresh run inline, an engine released on the main thread):** move it off the call or defer it past the return; keep the budget.
    - **No product work, only scheduling noise:** measure the script on an idle box and at gate load, 20 runs each, print the distribution, and set the budget to a value derived from the idle floor plus the measured noise, recorded in Decisions with the numbers. Do not move the budget without that measurement; UI stalls are never a known limitation.
  - verify: 10 consecutive passes of the script in remote GUI gates (the script listed 10 times in one `build.sh --gui`, release and fast), the worst `float_ms` printed and under the budget, zero FAIL lines.
  - size: M

- [x] M906.P10.T2 — m224: the eraser phase starts from a dark viewer
  - files: `Tests/gui/m224_brush_strokes.py` (`no_white_phase` ~90-101 and its "the viewer is dark before the stroke" check ~101, the clone phase before it, the call ~196, `is_dark`)
  - approach:
    - F11 - Texture Painting release GUI gate 51108086498 (after merging main 7a881d251b): "[eraser-no-white] the viewer is dark before the stroke" failed with the viewer grey (61,61,61) under the pen, while the clone section just before it passed. The script passed in the previous F11 gate 51047475038 (D3 L577).
    - The check reads the viewer's pixels once, straight after the phase set-up. The grey is a picture not yet replaced, or the clone phase's last frame still on screen. Print what the viewer holds at the check (the pixel's source: the paused-viewer picture or a leftover).
    - Make the phase wait on an observable condition: the viewer has finished its refresh (no render in flight, the frame shown is the one the phase set), then check dark. Do not skip the check or widen `is_dark`.
    - If the dark picture never arrives within `POLL_TIMEOUT_S` in some runs, it is a viewer refresh bug on pause: file it to the inbox with the numbers, and fail the script as today.
  - verify: 10 consecutive passes of `m224_brush_strokes.py` in remote GUI gates (release and fast), zero FAIL lines, plus a temporary run with the wait removed and a 300 ms delay in the viewer refresh failing the check (run id in the commit message).
  - size: M

- [x] ~~M906.P10.T3 — scene_projection_delegates: compare Cycles pictures at the same sample count~~ (moved to M1010 - Scene Projection Lens Check Samples)
  - files: `Tests/gui/scene_projection_delegates.py` (the "Lens None shows the lens-free picture again in Cycles" check and the picture comparison it makes: the allowed changed cells, fewer than 12 of about 13,700)
  - approach:
    - M501 - Lens Maps In The Scene gate 3 run 50867385007 (fast, 8561b71714): 93 passed, 1 failed. The script passed in M501 gates 1 and 2, and again when re-run on the same build (run 50874825835). The commit between gates 2 and 3 changes only map-file lenses, which the script does not use (D3 L331).
    - Suspected, not confirmed: the check compares two progressive Cycles pictures, and the lens picture was saved at 7 of 1024 samples, so the noise exceeds the allowed 12 cells.
    - Confirm it: log the sample count each picture was saved at and the number of changed cells in 20 runs. If the counts differ, wait before saving until both pictures report the same final sample count (a property or the render's "Rendering Done" state), and compare at that count.
    - Keep the 12-cell limit. If the cells over the limit at equal sample counts are real, it is a product bug (the lens path left on after Lens None): file it to the inbox with the pictures.
  - verify: 10 consecutive passes in remote GUI gates (fast), the script printing equal sample counts for the two pictures in each, zero FAIL lines.
  - size: M

- [x] ~~M906.P10.T4 — usd_lightlink: wait for the stage after Add After and after each row edit~~ (moved to M1012 - USD Light Link Script Row Waits)
  - files: `Tests/gui/usd_lightlink.py` (the "[3 row buttons]" section; on `milestone/m567-usd-light-linking` until M567 - USD Light Linking merges, so start from main if it has, otherwise through M567's lane), `Engine/Nodes/Scene/` light-link row handling only if the wait shows a product race
  - approach:
    - Gate run 50948744284 (M567 gate, after merging F38): 8 checks in "[3 row buttons]" failed because a row added with Add After and then edited straight away did not reach the stage before the next check. The same SHA's code passed all 267 checks in gate 50969294597, and a new unit test that edits the added row while render writes are queued passes (D3 L489).
    - The script checks at once. Add `processEvents` and a wait on the observable condition after Add After and after each row edit: poll until the stage shows the edit (the row's authored value read back), with `POLL_TIMEOUT_S` as guard.
    - If the stage never shows the edit within the guard in some runs, it is the product's queued-write race the unit test did not hit: file it to the inbox with the gate log.
  - verify: 10 consecutive passes of `usd_lightlink.py` in remote GUI gates (fast), zero FAIL lines; the 8 checks fail with the wait removed and a 200 ms delay on the render write (run id in the commit message).
  - size: M

**Phase 906.10 gate:** each task's repeats, zero FAIL lines.

**Verification gate:**
- Every phase gate is met, counted in FAILED lines or "passed X of Y", never PASSED.
- Two consecutive full fast gates (`build.sh --tests`) list none of this milestone's tests in `test.sh`'s retried-case summary.
- The four GUI scripts of Phase 906.10 pass 10 times in a row in remote GUI gates.
- PR CI (debug, release) is green.

## Evidence

Every inbox report filed against these tests, by run id. "retry" means it passed the ctest retry; "both" means it failed the run and the retry. Inbox line ranges are those of `PLAN/INBOX.md` on 2026-12-18 (O = the owned/pending block near the top of the file). (D L…) marks reports from the 2026-12-20 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain. (D3 L…) marks reports from the 2026-12-22 inbox drain, by their `PLAN/INBOX.md` line numbers before that drain.

**USDRenderMoonRayDeepTest, fog tolerance family:** moved to M958 - MoonRay Deep Fog Test Flakes's `## Evidence` (user, 2026-12-20).

**MoonRay deep after M958 (watch only).** M958 - MoonRay Deep Fog Test Flakes merged to main as 5f4888601b (PR #745, 2026-12-22) and fixes the five fog tests. Every branch below was checked with `git merge-base --is-ancestor 5f4888601b <sha>` where a SHA is recorded, and none contains M958; the two reports without a SHA were filed before M958's PR CI run 51012036783. So none of these reports is evidence against the fix. The one branch with M958 that ran the suite, F26 PR CI run 51042445839 (a836501469), passed `USDRenderMoonRayDeepTest` first time (D3 L556). **A report from a branch that contains 5f4888601b is real new evidence**: say so, and send it to M958's owner. `ACardInsideFog*` has no report in this drain.
- `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`:
  - Nightly dispatch run 50676174643 (job 156371396360, `ci/nightly-link-memory`, PR #740): release ctest, `USDRenderMoonRay_Test.cpp:3517` expected `worstDeep <= 1.5 * repeatDeep + 2e-3`, got 0.0596319 and 0.0231442; the same test passed on the same code in run 50662302849. Predates M958 (D3 L226).
  - M883 PR CI 50842946968 (a62075e495): :3517 and :3518, retry. Predates (D3 L324).
  - M576 gate 50887179447: failed on the rerun. No SHA; predates (D3 L408).
  - M486 gate 50920211741: failed on both runs. No SHA; predates (D3 L438).
  - F26 gate g6 50961390661 (bc08e89627): retry. Predates (D3 L510).
  - F26 PR #635 CI 50996307730 (1c610513db, debug): failed on both passes. Predates, the branch was then merging M958 (D3 L528).
  - M886 gate 2 51114913542 (b854ff0388): both, worstDeep 0.0251 vs bound 0.0231, worstFlat 0.0251 vs 0.0232. Predates (the branch lacks 5f4888601b, though the run is later than M958's merge) (D3 L567).
  - M578 PR CI 51050833271 (83bd12ae55, failed-job rerun): failed on the retry with `OpacityOnlyGivesFogTheCoverageOfFull`. Predates; the branch has M958 since (869f1b3683), so a repeat after that is new evidence (D3 L565).
- `OpacityOnlyGivesFogTheCoverageOfFull`:
  - M578 PR CI 51015524701 (0c3e89204e): worst 0.116 vs 0.01 at :3738, retry. The reporter finds the miss large for a flake. Predates (D3 L42).
  - M567 gate 50873896326: no SHA; predates (D3 L363).
  - M577 gate 50966071763 (40ed9e7685): worst 0.115 vs 0.01, failed on the ctest rerun; the third recorded occurrence. Predates (D3 L493).
  - F34 sync gate 51047139916 (3fcef1e221): retry. Predates (D3 L36).
  - F26 PR #635 CI 50996307730: both. Predates (D3 L528).
- `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender`:
  - M501 gate 1 50839599792 (d436d07370), shard 2: failed at :3938 in the parallel run, retry. Predates (D3 L257).
  - M367 gate 50892276222: no SHA; predates (D3 L426).
  - M581 PR #754 CI 50925853160 (a8132cf5fc, docs only, F38 branch): RMSE 0.00143 vs 6e-4, retry. Predates (D3 L113).
- `FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog`: M578 PR CI 51050833271 (83bd12ae55): failed at 2580 ms, then the retry failed the two tests above. Predates (D3 L565).
- `VolumeCompressionResMergesFogSamples`:
  - M501 gate 3 50867385007 (8561b71714): :3632, worst 0.125 vs 0.01, retry. Predates (D3 L331).
  - M720 gate 50940740961 (branch based on main 510484031a): :3764, worst 0.125 vs 0.01, failed on rerun. Predates (D3 L462).
- Case not named (`USDRenderMoonRayDeepTest` failed, passed on retry; the case may be the abort case M908 - MoonRay First Pass Blocks Cancel owns):
  - M501 gate 8 50923991283 (4849cff90b), shard 2 (D3 L134).
  - M636 gate g4 50895618223 (b9f15c20be), shard 1 (D3 L197).
  - M778 gate 50928360210, and M486 gate for 72fae565c1 (D3 L446).
  - Nightly runs 50700500288 (release), 50731069658 (release) and 50742501264 (GPU-off): failed in the parallel run, passed on the serial retry; PR #740's branch (D3 L234, L238, L245).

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
- M590 gate 50448330547 (b064c67003), shard 1: retry (D L165).
- `STMapReturnsPromptlyAfterAnAbort` (a different case): F34 main-sync gate 51018419884 (7d530ee2ca): 49.5 ms against a 48.9 ms limit (25% of 195 ms), retry (D3 L48).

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
- Part4: retry in M483 gates 6 50589593437 and 9 50597054096 (D L8).
- Part4: retry in M324 gate 5 50550285791 (D L24).
- Part4: retry in M491 gate 1 50430366020 (D L52).
- Part4: retry in M471 fast gate 50379684734 (c8aff985bb), shard 1 (D L97).
- Part4: retry in M563 gate 50426735009 (17426000c3), shard 2 (D L140).
- Part4: 300 s timeout, 93.5 s on retry, in M498 gate 50512965154 (D L244).
- Part4: in M897 gate 4 50528395892 (D L262).
- Part4: 300.8 s timeout, retry, in the F34 main-merge gate 50561528018 (D L316).
- Part4: retry in M573 release gate 50568191992 (2da14da3b0), shard 1 (D L327).
- Part4: retry in M222 gate 50577985105 (220e3eb970), shard 2 (D L340).
- Part4: 300 s timeout, retry, in M500 gate 50583799830 (D L350).
- Part4: 300 s timeout, retry, in M524 gate 50607428596 (D L374).
- Part4 and AovFilm: timeouts on a slow runner in M573 PR CI 50598279086, debug (D L379).
- Part4: retry in M633 gate g2 50745632540 (D3 L204); in M633 gate g1 (release, 097be2fced), shard 2 (D3 L211); in M628 gate g1 50676211369 (release, 1edb599a2b), shard 1 (D3 L218).
- Part4: 300 s timeout in M636 gate g2 50833924640 (ae5e3d51f9, release), shard 2, retry; 300 s timeout again in g3 50852131235 (e26ce3c5bf), retry (D3 L197).
- Part4: 300 s timeout, retry, in M486 gate 50843625664 (fast, 3b15693cdf) (D3 L264).
- Part4: 300 s timeout, retry, in M501 gate 2 50853459953 (fast, 4aa9d215a1), shard 2 (D3 L299).
- Part4: retry in M565 gate g3 50854077006 (fast, 34f5f2f932), shard 2 (D3 L190).
- Part4: retry in M367 gate 2 50856212910 (fast, 4cb0cbe43d), shard 1 (D3 L287).
- Part4: retry in M486 gate 50893981711 (D3 L422).
- Part4: 300 s timeout, retry, in M576 gate 50901602946 (D3 L434).
- Part4: 300 s timeout once, retry, in M486 gate 50920211741 (D3 L438).
- Part4: retry in M576 gate 50949486552 (acb34283cd) (D3 L466).
- Part4: timeout, retry, in M577 release gate 50966071763 (40ed9e7685) (D3 L493).
- Part4: retry in M501 - F34 sync gate 51047139916 (3fcef1e221); no gtest failure line, probably the watchdog or a timeout (D3 L36).
- Part4: retry in M488 gate 51054803185 (72141d0bab) (D3 L541).
- Part4: retry in M885 gate 6 51032260285 (fast, a57bf57fba) (D3 L54).
- Part4: 300 s timeout, retry, in M889 gate 3 51210241226 (809b69eded) (D3 L598).

**Backends/NatronUtilityCancelLatency.**
- F26 gate 48168001386: 300 s timeout (L173).
- F26 PR #635 CI 48392043841 (c4a5ed45b8) (L173, L184):
  - `AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` (RasterFilm, 68 s) failed;
  - attempt 1 failed at 279 s, attempt 2 timed out at 300 s;
  - the serial re-runs passed in 131 s and 140 s.
- M852 gate 48484036067: timeout, shard 2 (L208).
- M783 PR CI 49462813286 (6b64c7eba6): retry (L163).
- M834 PR CI 49967211393: one-off timeout, retry (L72).
- M308 gate 10 50412291549 (3416a71189): `AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4`, retry (D L64).
- M573 PR CI 50598279086, debug, slow runner: timeout (D L379).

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
- M477 gate 50390289145: `AnEngineLostTwiceRendersTheFinalSamplesWithAWarning`, 57 of 64 (:4341) (D L102).
- M948 fast gate 50438421849 (785bf6ba2a), shard 2: retry (D L160).

**USDComponentThumbnailTest.**
- M734 gate on 2eca939661, shard 2: retry (L328).
- M467 gate 49486800093 (c7d8f277d7): `AKnobChangeCancelsTheWriteThumbnailInFlight`, 2 renders against 1 (:1267), retry (L421).
- M878 gate 49544606585: failed twice; it was listed among M878's own fixes, so it may not be this race (L436-446).
- M515 gate on 1a4f27ad0e: `AKnobChange…`, retry (L618).
- M324 gate 3 50536294381: `ASecondWriteThumbnailCancelsTheFirst`, 57 ms, retry (D L32).

**RenderIsolation.**
- M776 gate B 49316535667 (f8ca556563), shard 2: retry (L281).
- M548 g5 on 77cf52baa0, shard 2: retry (L285).
- M570 gate 4 on 9dd3a575a1: `LoweringParallelRendersMidRenderFinishes`, retry (L618).
- M308 gate 11 50423679686 (1c359b94cf): `LoweringParallelRendersMidRenderFinishes`, retry (D L56).
- M201 gate 8 50422540675: retry (D L60).
- M471 fast gate 50433718835 (616e3d0c60), shard 1: retry (D L151).
- M500 gate 50589758277 (dab818e478): 1.7 s, retry (D L352).
- M367 gate 2 50856212910 (fast, 4cb0cbe43d), shard 1: `LoweringParallelRendersMidRenderFinishes`, failed after 76 ms, retry (D3 L287).

**GeoWrangleGpuTest.**
- M548 release gate 49343956030 (0f1437d142), shard 1: retry (L303).
- M410 gate 49612931227: retry (L456).
- M878 release gate 49654802733 (78953d27cc): retry (L489).
- M513 gate 1 50609811310: a case, retry (D L4).
- M969 gate 1 50932403760 (fast, e777996281), shard 1: segfault, retry (D3 L106).

**ParticleSolverGpuGraphTest.**
- F25 gate 49625592939, shard 1: retry (L151).
- PR #635 CI 48392043841 attempt 2: 300 s timeout; 87 s on the serial re-run (L182).
- M565 PR CI 50866974998 (4b75b4b46e, debug): `AnAbortWithManySubstepsQueuedStopsPromptly`, 290 s, retry (D3 L176).
- M884 PR #748 CI 50935661444 (1edfb5911d): retry (D3 L92).
- M886 PR CI 51148825981 (36f185861f, debug): retry (D3 L594).

**USDRenderMoonRayLooksTest.**
- M859 gate 49236266224, shard 2: `GoldenProcedurals`, "mcrt exited due to signal 11", retry (L254).
- M835 PR CI 50219104172 (bbc8741421), debug: 300 s timeout, retry (L627-633).
- M201 PR CI 50457116770, debug: timeout (D L44).
- M590 PR CI 50477620667, debug: timeout, retry (D L225).
- M498 PR CI 50546667954: 300 s timeout, 128.9 s on retry (D L303).
- M573 PR CI 50598279086, debug, slow runner: timeout (D L379).
- F26 PR #635 CI 50996307730 (1c610513db, debug): 300 s timeout, retry (D3 L528).
- F26 PR CI 51042445839 (a836501469): passed only on retry, the same three tests as run 50996307730 (D3 L556).

**USDRenderRefineTest.MoonRayRefinesUpToTheSettingsSamples.**
- M845 run 49392396971 (adec3cfeb0): both, `engineLost` true (:229) (L351).
- F35 ship gate 49420331993 (91ce824768): retry (L391).
- M369 gate 49691748164: suite, retry (L493).

**NatronUtilityGoldenTest.TexturedSubdivisionGpu**, and `NatronUtilityGoldenTest` reports that name no case.
- M483 gate 6 50589593437: retry (D L8).
- M483 gate 5 50584061577 (4ede013bc7): failed after 122 s, retry; the third time in two days (D L12).
- M324 gate 5 50550285791 (d5c976ce86): after 121 s, retry (D L24).
- M324 gate 3 50536294381 (6b801bae82): after 122 s, retry (D L32).
- M590 gate 50468559031 (19dcfa5755), shard 1: `NatronUtilityGoldenTest`, retry (D L191).
- F13 sync gate 50479254955 (2af4fb6edc): `NatronUtilityGoldenTest`, 138.96 s, retry (D L216).
- M590 PR CI 50477620667, debug: `NatronUtilityGoldenTest`, retry (D L225).
- M482 PR CI 50501220747 (9c484e6b20): 120 s, retry (D L240).
- M498 gate 50512965154 (c2ce7d2a88): `NatronUtilityGoldenTest`, 139.9 s, retry (D L244).
- M891 PR CI 50502882253, debug: 122 s (D L257).
- M498 PR CI 50531454550 (a85c2aa1d7), debug: `NatronUtilityGoldenTest`, 139.5 s (D L281).
- M317 PR CI 50536727588 (01985187ae), debug (D L292).
- M498 PR CI 50546667954: `NatronUtilityGoldenTest`, 156.9 s, retry (D L303).
- M500 PR CI 50594338145, debug: `NatronUtilityGoldenTest`, retry (D L368).
- M636 gate g2 50833924640 (ae5e3d51f9, release): `NatronUtilityGoldenTest`, 135 s, shard 1, retry (D3 L197).
- Runs 50834681568 and 50834910268: `NativeGolden.cpp:539`, parallel run, passed on the serial retry (D3 L310).
- M883 PR CI 50842946968 (a62075e495): `NativeGolden.cpp:539`, retry (D3 L324).
- M958 gate 50835319214 (release, 3ad9c88969), shard 1: 122 s, retry (D3 L253).
- Nightly 50731069658, release job: failed in the parallel ctest, passed on the serial retry (D3 L238).
- M633 gate g1 (release, 097be2fced), shard 1: `NatronUtilityGoldenTest`, retry (D3 L211).
- M222 gate g13 50895360446 (0209155649, release), shard 2: retry (D3 L148).
- M565 PR #746 CI 50906926213 (ca55f94334, debug): 122 s, retry (D3 L120).
- M576 gate 50901602946: 140 s, retry (D3 L434).
- M778 gate 50928360210: 122 s, failed then passed (D3 L446).
- M576 gate 50949486552 (acb34283cd): 120 s, failed on the rerun too (D3 L468).
- F26 PR #635 CI 50996307730 (1c610513db, debug): 122 s, retry (D3 L528).
- F26 PR CI 51042445839 (a836501469): retry (D3 L556).
- M885 PR #761 CI 51046437571 (a57bf57fba): retry (D3 L23).
- M886 PR CI 51148825981 (36f185861f, debug): retry (D3 L594).

**USDRenderMoonRayTest, other than the abort case** (that one is M908 - MoonRay First Pass Blocks Cancel's).
- F25 gate 8 50488061187: suite, retry (D L40).
- M308 gate 8 50395323599 (2aa661b776): suite, both shards and the rerun (D L76).
- M590 gate 50468559031, shard 2: retry (D L191).
- M590 PR CI 50477620667, debug: retry (D L225).
- M498 PR CI 50546667954: 143 s, retry (D L303).
- M499 PR CI 50574807367: 58.3 s, retry (D L336).
- M590 release gate 50587448289 (7a81109fa3), shard 2: retry (D L360).

**Suites newly near the 300 s timeout:** `NatronUtilityLights`, `Backends/NatronUtilityDeep`, `Backends/NatronUtilityProjection`, `Rows/EdgePolicyMatrixTest`, `CardProject25DGpuTest`.
- `NatronUtilityLights`: timeout in M201 PR CI 50457116770, debug (D L44).
- `NatronUtilityLights`: timeout, retry, in M590 PR CI 50477620667, debug (D L225).
- `NatronUtilityLights`: 300 s timeout, 41 s on retry, in M482 PR CI 50501220747 (D L240).
- `NatronUtilityLights`: 300 s timeout, 41.7 s on retry, in M498 PR CI 50546667954 (D L303).
- `Rows/EdgePolicyMatrixTest`: 300.2 s timeout, retry, in M500 gate 50578353521 (e04a1f14ff) (D L338).
- `Rows/EdgePolicyMatrixTest`: 300 s timeout, retry, in M500 gate 50583799830 (D L350).
- `CardProject25DGpuTest`: 300.3 s timeout, retry, in M500 gate 50583799830; it gained scene-lens GPU cases in M499 - Scene Lens In Projection Nodes (D L350).
- `Backends/NatronUtilityDeep`: 300 s timeout, retry, in M524 gate 50607428596 (D L374).
- `Backends/NatronUtilityDeep` and `Backends/NatronUtilityProjection`: timeouts on a slow runner in M573 PR CI 50598279086, debug (D L379).
- `NatronUtilityLights`: retry in M565 PR #746 CI 50906926213 (ca55f94334, debug) (D3 L120).
- `Rows/EdgePolicyMatrixTest`: timeout on shard 2, retry, in M501 gate 7 50914825596 (fast, e08c283dc3) (D3 L162).
- `Rows/EdgePolicyMatrixTest`: retry in M969 gate 51004522280 (e96420c3a5); the second retry that week (D3 L68).
- `Rows/EdgePolicyMatrixTest`: retry in F34 main-sync gate 51018419884 (7d530ee2ca) (D3 L48).
- `CardProject25DGpuTest`: 300 s timeout, retry, in M501 gate 1 50839599792 (d436d07370); M501 adds cases to it and its lane diagnoses that one (D3 L257).

**USDRenderNodeTest.**
- M878 release gate 49617397065: retry (L460).
- M897 gate 3 50520277813: retry (D L250).
- M897 gate 4 50528395892: `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory`, 90 s; passed one retry and failed another (D L262).
- M897 gate 7 50550878598: retry (D L294).
- M884 gate 4 50923506622 (fast, 1edfb5911d), shard 1: `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`, 66 s, retry (D3 L127).
- M565 gate g3 50854077006 (fast, 34f5f2f932), shard 1: `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` at `USDRender_Test.cpp:6018`, "the render did not converge in 60 s" on llvmpipe, retry (D3 L190).
- M885 gate 5 51011559265 (fast, d3f2cf6269), shard 1: `FreeGpuMemory…`, 93 s, retry (D3 L61).
- M885 gate 6 51032260285 (fast, a57bf57fba): `AConvergedProgressive…LetsALostGpuRecover` (61 s) and `FreeGpuMemory…` (81 s), retry; three gates in a row (D3 L54).
- F35 main-sync gate 51100896661 (fa032e51c6): failed once, retry (D3 L569).
- M886 gate 2 51114913542 (b854ff0388): `AConvergedProgressive…LetsALostGpuRecover`, retry (D3 L567).
- M886 gate 3 51135763322 (ad431efc58): retry (D3 L571).
- M887 gate 2 51158592746 (5948357f9a): `FreeGpuMemory…`, 101 s, retry (D3 L584).
- M889 gate 1 51177802918 (93a405cee7): `FreeGpuMemory…`, 101 s, retry (D3 L590).
- M889 gate 2 51195590373 (430bf6d21d): retry (D3 L596).

**GUI script flakes (Phase 906.10).**
- `m709_unthreaded_viewer_close.py` "[float] floatPane returns within 100 ms":
  - F11 - Texture Painting GUI gate 50966211833 (fast, 6e7ff7177a after merging main): 108.7 ms; earlier passes 81.1 ms (release) and 40-77 ms in other gates. The reporter's candidate: main's 100 ms overlay refresh timer while the 3D view is shown, if `floatPane` processes events (D3 L86).
  - F11 release GUI gate 51047475038 (ship/f11-texture-painting 26528f1fcc): 135.5 ms; the GUI-only rerun 51067169289 on the same build passed at 93.7 ms. The previous release gate passed; earlier fast gates hit 108.7 and 124.3 ms (D3 L30).
  - F11 release GUI gate 51108086498 (after merging main 7a881d251b): 122.1 ms, the second time in two F11 gates (D3 L577).
- `m224_brush_strokes.py` "[eraser-no-white] the viewer is dark before the stroke": F11 release GUI gate 51108086498: viewer grey 61,61,61 under the pen; the clone section just before it passed; it passed in gate 51047475038 (D3 L577).
- `scene_projection_delegates.py` "Lens None shows the lens-free picture again in Cycles": M501 gate 3 50867385007 (fast, 8561b71714), 93 passed and 1 failed; passed in M501 gates 1 and 2 and on a re-run of the same build (run 50874825835). Suspected: two progressive Cycles pictures compared at different sample counts, the lens picture saved at 7 of 1024 (D3 L331).
- `usd_lightlink.py` "[3 row buttons]": M567 gate 50948744284 (milestone/m567-usd-light-linking after merging F38): 8 checks failed, a row edited straight after Add After had not reached the stage; the same code passed all 267 checks in gate 50969294597 (D3 L489).

**Watch only** (single report, or not on main):
- `GeoSpreadsheetOrderTest`: M515 gate 6, retry (L618).
- `USDRenderAovTest.TheLayersAndHashFollowTheRenderVarsOfTheRenderer`: M579 gate 3, retry (O L675-679).
- `Seeds/LiveSessionConvergenceTest.ConcurrentRandomEditsConverge/17`: M145 gate 49657158811 (167a1a5464), shard 2, retry (L477).
- `PhotoFilterPerf.Query100kUnder200ms`: M861 gates 48320354000 and 48343612350 (554 ms against 200); M862 gate 48458643631 (678.3 ms against 500) (L169, L188). F45 branch only.
- `USDTexturePaintSyncTest.PenUpLandsIdleBeforeItsPagesSync`: M845 run 49202647171 (4f5e7d955c), 3410 ms against 3000 (:7941) (L222). F11 branch only.
- `USDTexturePaintTest`: M878 debug gate 49684829971 (78953d27cc), retry (L497). F11 branch only.
- `USDRenderMoonRayEveryShader1Test`: M308 gate 11 50423679686, timeout, retry (D L56).
- `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` (`Tests/OverlayPointMap_Test.cpp:1286`, `released.expired()` false: a reference still held when checked): not on main, F34 - Scene Lens Distortion's branch. Retry in F34 gate 51047139916 (3fcef1e221) (D3 L36), F34 main-sync gate 51018419884 (7d530ee2ca) (D3 L48), and M969 gate 50985842843 (5e5e64a98d) (D3 L80). Three reports: tell F34's owner, who works it on that branch.
- `USDRenderCyclesProjectionTest.Project3DUndoesTheLens` "through the lens": M969 gate 50985842843 (5e5e64a98d): p99 0.00138 vs 0.0005, worst 0.0129 vs 0.01, 2 of 1443 pixels over (Cycles sample noise); retry. Not on main (D3 L80).
- `NatronUtilitySamplingDelegate`: a crash. M628 gate g1 50676211369 (release, 1edb599a2b), shard 1, retry (D3 L218); M524 gate 50841613629 (fast, 79dd34ef2a): `***Exception: SegFault` after 9.45 s in the parallel run, retry (D3 L268). Two reports; a third makes it a task.
- `GeoDisplayMarkersTest.ServedFogVolumeGetsAVolumeGuideAtItsPath`: F26 PR #635 CI 50996307730 (debug), retry (D3 L528); F26 PR CI 51099277018 (ff9d1a68f2), retry (D3 L579). Two reports.
- `SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit`: M484 PR #751 CI 51096335477 (6a0dd21fa4, debug): 711 ms, retry (D3 L573).
- `USDShaderTweakCyclesTest`: Nightly 50731069658, GPU-off job: failed in the parallel run, passed on the serial retry (D3 L238).
- `Backends/NatronUtilityCancelTest`: M885 PR #761 CI 51046437571 (a57bf57fba), retry (D3 L23). `Backends/NatronUtilityCancelTile`: M578 gate 50992183412 (fast, 446716c568), retry (D3 L74).
- `USDTexturePaintPrepareTest` and `USDTexturePaintTest`: F11 PR CI 51156556371 (debug), timed out on the first pass, retry. F11 branch only (D3 L588).

## Decisions

- 2026-12-18 — **Ordering:** the WarpChain and ViewerRefine phases start with a repeat on main, because every report of those two families came from a branch whose head does not contain M835's squash merge 0332904be6, which already carries a fix for each. Planner, from `git merge-base --is-ancestor` on the recorded SHAs.
- 2026-12-20 — (user) Phase 906.1, the MoonRay deep fog family, moved to its own milestone, M958 - MoonRay Deep Fog Test Flakes, placed first among todo rows, because the suite now fails its ctest retry and blocks PR CI on unrelated branches. Its tasks are struck through here with a pointer, and its evidence moved with it.
- 2026-12-22 — (PM, natron-executor-4) P10.T3 not worked here: the "Lens None shows the lens-free picture again in Cycles" check exists only in `feature/f34-scene-lens-distortion`'s `Tests/gui/scene_projection_delegates.py`; main's copy has no lens check. Same rule as Scope's other not-on-main cases; split out as follow-up row M1010 - Scene Projection Lens Check Samples (tag for F34 - Scene Lens Distortion requested via the inbox). P10.T4 waits for `usd_lightlink.py` to reach main with M567 - USD Light Linking.
- 2026-12-22 — P2.T1 release: `--repeat-test WarpChainAbortLatency:30 --repeat-parallel 8` on main 93424c738d, run 51227265996: passed 30 of 30, zero FAILED lines. Worst stop as a fraction of the unaborted render: STMap 0.165 (92.1 ms; limit 0.25), LensDistortion 0.140, SplineWarp 0.072, Roto 0.054, WholeChain 0.016. The same run's ctest had `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` fail once (53.7 s) and pass on retry — M908's case (Scope: Out), reported to it. Debug repeat pending.
- 2026-12-22 — P3.T1: built kernels are shared per device through `GpuPipelineCache::kernel()` (SPIR-V + description key), covering the WavefrontGpu, GpuTracer and film kernels; `Stats` gains `kernelBuilds`/`kernelHits`. The test fixtures still make a device per case, so suites save only within a case; a suite-wide shared device was not done (test isolation). Fast gate 51228153494 (574e6505bb, `--ctest-regex 'NatronUtility|ParticleSolverGpu|CardProject25D'`, 69 entries): all green, `ASecondExecutorOnTheDeviceBuildsNoKernels` OK. Suite times there (fast, regex-only load) vs main's release full ctest in 51227265996 (not a like-for-like pair): Part3 58 vs 158 s, Part4 89 vs 297 s, Lights 47 vs 113 s, Deep 161 vs 177 s, Projection 124 vs 143 s, CancelLatency 296 vs 404 s. CancelLatency at 296 s under a light load is P4's problem.
- 2026-12-22 — P4.T1: run 48392043841 (PR #635, 3 attempts; job logs in `.local/tmp/m906-p4-evidence/`). No stop ever came near `kCancelBound`: worst 52.2 ms in any read log. Attempt 1's `/4` (RasterFilm) failure was an exception, not an assertion: "WavefrontGpu could not wait for a pass: vkWaitSemaphores timed out" after 68 s, under 4-way load. Attempt 2 hit the 300 s ctest timeout mid-`/4`; attempt 3 passed at 291 s. In fast gate 51228153494 the suite took 296 s: 25 cases, the GPU backends 10-16 s each (~270 s), all in warm compiles and `renderToTheEnd` full renders, not stops. So P4.T2 is a wall-time fix (3 × serial rule or split) plus the pass-wait timeout under load. The parallel-3 repeat runs as P4.T2's verify (same command), so it is not run twice.
- 2026-12-23 — P5.T1 release: `--repeat-test USDRenderViewerRefine:30 --repeat-parallel 8` on main 93424c738d (scratch branch `ne4/m906-main-repeats`), run 51239453791: passed 30 of 30, zero FAILED lines; the run's full ctest also had no retries. Debug repeat pending.
- 2026-12-23 — P7.T4 crash half (code d1a0b636cd): the shared MoonRay fixture (`MoonRayShaderTestUtils.h`) holds a `LogCapture` per test and prints the last 200 notices on failure or "exited due to signal". A future mcrt core lands nowhere in today's gates: the ctest legs run in a container whose `core_pattern` is the host's (piped), so test.sh only logs that; where the pattern is writable it writes cores into `ctest-logs/stall-shard<N>/`, already uploaded. A runner pre-step (`sudo sysctl kernel.core_pattern=...` on the hosted VM, which shares the kernel) would get cores into gates; not done without a second occurrence (task rule). The timeout half needs serial times and is still open.
- 2026-12-23 — P2.T1 debug: the same repeat on main in debug, run 51239301002: passed 30 of 30, zero FAILED lines in the repeat. Worst stop fractions: STMap 0.137 (347 ms), LensDistortion 0.118, Roto 0.101, SplineWarp 0.070. With release (51227265996) also clean, M835's retry holds: **P2.T2 not needed**, checked off as such. STMap's worst (0.165 of 0.25, release) is inside the bound with margin, so no event-based abort for it either. The run's ctest failed only on `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (M908's, Scope: Out), reported to M908.
- 2026-12-23 — P7.T5: `--repeat-test USDRenderRefine:30 --repeat-parallel 8` on main 93424c738d, release run 51250365006: passed 30 of 30, zero FAILED lines, and the full ctest had no retries. M846 ended the engine-lost flake.
- 2026-12-23 — P4.T2 (code e93c17c8e4): debug `--repeat-test NatronUtilityCancelLatencyMeshes:30 --repeat-parallel 3`, run 51243065372: passed 30 of 30, zero FAILED lines, worst stop 65.9 ms (bound 500, half-bound 250). Its full debug ctest (1583 entries, all green): the three new entries took Meshes 140 s, Points 137 s, PixelPoints 56 s, against the old single suite's 296-404 s. Only retry: `USDRenderMoonRayTest` (M908's). Release repeat pending.
- 2026-12-23 — P5.T1 debug: the same repeat on main in debug, run 51255749383: passed 30 of 30 (all iteration rc 0). With release clean too, **P5.T2 not needed**. That run's full debug ctest failed `NatronUtilityRasterPart4` (Timeout at 300 s, on main without P3.T1's kernel sharing; P3.T2/T3's case) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (M908's).
- 2026-12-23 — Inbox flake reports folded in (other PMs' gates): `USDRenderMoonRayTest` retry-only (51231222598, M908's); `NatronUtilityGoldenTest.TexturedSubdivisionGpu` retry-only in 51231222598, PR CI 51198126321 and 51245942904 (P9.T1's evidence); `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` retry-only in 51245942904 (79 s) and 51251496402 (126 s) (P7.T6's evidence); `NatronUtilityRasterPart4` retry-only in 51251496402 (P3.T2/T3).
- 2026-12-23 — P3.T2/P3.T3 (code 112d185f79): times read from the branch's loaded four-way full ctests (with P3.T1), which bound the serial times from above: Part2 164/150/57 s (debug/release/fast), Part4 200/186/89, EdgePolicyMatrix 174/145, Deep 143/145/161, Projection 114/118/124, Lights 80/65/47, Part3 85/54/58, CardProject25DGpu 31/28/29. Part4 split along its natural seam: the four fused-pass cases moved into a new `NatronUtilityRasterPart6` (Part4 keeps the 8 submission cases). Part2, `Rows/EdgePolicyMatrixTest`, `Backends/NatronUtilityDeep` and `Backends/NatronUtilityProjection` get 900 s entries (×3 > 300). Lights, Part3 and CardProject25DGpu stay under the rule. EdgePolicyMatrix's no-timeout retries still need their assertion read.
- 2026-12-23 — P7.T1 release: `--repeat-test RenderIsolation:30 --repeat-parallel 8` on main 93424c738d, run from `.local/tmp/ne4-m906-p7t1-rel.log`: passed 30 of 30. Debug repeat pending. Its full ctest had two retry-only passes: `USDRenderMoonRayTest` (M908's) and `NatronUtilityGoldenTest.TexturedSubdivisionGpu`, which failed with "The Natron Utility render made no progress for 120.007 s and was stopped" (121.4 s) — the renderer's no-progress stop, not a wrong image: P9.T1's lead.
- 2026-12-23 — P9.T1 cause (consultant, opus; notes in `.local/tmp/m906-p9t1-diagnosis.md`): a product bug in what the Utility delegate reports. At 1 pixel sample a GPU frame reports nothing between frame start and the end of its only pass, so executor build, uploads and lavapipe's per-kernel JIT at first dispatch all count against `ProgressWatch`'s 120 s limit; under 4-way load they exceed it. No single submit passed the 30 s device timeout. Fix in progress: the GPU frame publishes its phase as `renderProgressAnnotation` (compile, uploads, each submit), the executor wait keeps the clock moving while it compiles, and a delayed-phase regression test with a 1 s limit.
- 2026-12-23 — P6.T1 release: `--repeat-test USDComponentThumbnailTest:50 --repeat-parallel 8` on 7d8c14776c+ (branch head), run 51262251780: passed 50 of 50; probes show 600 hydra passes, 150 of them skipped by the new stopped check. The full ctest (1583) was green with no retries. Debug repeat and the negative control pending.
- 2026-12-23 — P6.T1 debug: the same repeat in debug at parallel 4, run 51264451060: passed 50 of 50, 150 passes skipped. Full debug ctest green; one retry-only pass, `NatronUtilityGoldenTest` (P9.T1's, fix 9129464010 not in that build). Negative control (scratch branch `ne4/m906-negctl`, the skip removed) running.
- 2026-12-23 — P9.T1 fix (code 9129464010): the GPU frame publishes its phase (`WavefrontPhase`, as `renderProgressAnnotation`): executor/kernel compile, materials, scene build, table and texture uploads, draw, and a step per finished submit or pass wait; a blocked submit adds nothing, so a hang is still stopped. New serial suite `NatronUtilityGpuPhase` (3 phases × 0.7 s under a 1 s limit finish; one 2 s phase is stopped and named). Fast targeted run 51278832833 (`NatronUtility|HydraRenderWatchdog|ParticleSolverGpu|CardProject25D|USDRenderNode`, 75 entries): all green. Part4 50 s and Part6 29 s after the split; `TexturedSubdivisionGpu` 93 s even here, so the case is slow in itself. Repeats pending.
- 2026-12-23 — P9.T1 baseline on main, debug `--repeat-test NatronUtilityGoldenTest:20 --repeat-parallel 4`, run 51274116145: passed 20 of 20; `TexturedSubdivisionGpu` 16-43 s per iteration. So the 120 s stop needs the full four-way ctest load (93-134 s there), as the diagnosis says. The run's ctest: one retry-only pass, `USDRenderMoonRayTest` (M908's).
- 2026-12-23 — P7.T2: `--repeat-test GeoWrangleGpuTest:30 --repeat-parallel 8` on main, release run 51275914361: passed 30 of 30 (suite 25 s in the full ctest, no retries). The three recorded failures (49343956030, 49612931227, 49654802733; excerpts in `.local/tmp/m906-p7t2/`) are all a SIGSEGV in `ADeviceLostMidRunRerunsOnTheCpu`, not a timeout or a wrong value: a lavapipe worker thread crashes while the main thread tears the runtime down after the simulated device loss (`GpuParityRuntime` dtor → `GpuRuntime::teardown` → `GpuTransfer` dtor → `drainQueues` → `vkDeviceWaitIdle`). A teardown-ordering product bug; fix in progress.
- 2026-12-23 — P3.T2/T3 fast gate 1 (112d185f79), run 51274367697: 1584 entries green; no NatronUtility, AovFilm, EdgePolicyMatrix or CardProject25D retry. Only retry: `USDRenderMoonRayTest` (M908's). Times: Part1 40, Part2 89, Part3 65, Part4 90, Part5 41, Part6 37, Lights 80, Deep 164, Projection 129, EdgePolicyMatrix 154, Golden 50, CardProject25DGpu 27 s. Gate 2 runs on the next branch head.
- 2026-12-23 — P7.T2 fix (code 3074183711): `injectFault(DeviceLost, 4)` marks the device lost on its 4th counted submit while the earlier uploads still run on the (healthy) lavapipe device; `~GpuRuntime` skipped `waitIdle` on a lost device, and `teardown()` freed the pool, caches and registry before `~GpuTransfer` drained the queues, so a late copy wrote freed memory under load. `teardown()` now drains the device's queues after `finishRetiring()` and before the resets, matching what `recreate()` already did. No regression test: whether a destroy under a pending lavapipe copy crashes depends on driver memory reuse. Left alone (noted for review): after a loss `GpuRuntime::wait/upload/download` return at once, so callers can free host memory a pending imported copy still uses; waiting on lost-but-not-abandoned values would cost a 60 s stall when a dependent submit was refused. `NativeGpuParity.cpp` `Impl::buffers` is destroyed before its runtime drains.
- 2026-12-23 — P6.T1 negative control: with `renderGuarded`'s `if (skipped) return false;` removed (scratch branch, deleted), fast run 51283454688 `--ctest-regex USDComponentThumbnail`: `ACancelAfterTheLastAbortCheckStartsNoRender` failed at USDComponentThumbnail_Test.cpp:1298 and on rerun; every other case passed. With release and debug 50/50, **P6.T1 done**.
- 2026-12-23 — P4.T2 release: `--repeat-test NatronUtilityCancelLatencyMeshes:30 --repeat-parallel 3` on 112d185f79, run 51277448994: passed 30 of 30. Full release ctest: Meshes 130 s, Points 106 s, PixelPoints 54 s; only retry `USDRenderMoonRayTest` (M908's). Fast gate 1 (51274367697) had no CancelLatency retry; gate 2 pending.
- 2026-12-23 — Fast gate 2 on 3074183711 (P3 split/timeouts, P9.T1 phases, P7.T2 teardown), run 51291789549: 1585 entries green; only retry `USDRenderMoonRayTest` (M908's). No NatronUtility, CancelLatency, EdgePolicyMatrix, Golden, GeoWrangleGpu or USDRenderNode retry. Times: CancelLatency Meshes 124 / Points 143 / PixelPoints 50, Deep 154, Projection 120, EdgePolicyMatrix 168, Golden 135 (passed, where the old 120 s stop would have fired), GpuPhase 14, Part1-6 49/77/72/79/45/33 s. With gate 1, **P3.T2 and P4.T2 done**. P3.T3 still needs its debug PR CI run (at the PR).
- 2026-12-23 — P7.T3 and P7.T4's timeout half (code 10690ccbd8): `ParticleSolverGpuGraphTest` (87 s alone; loaded 66 release / 72 fast / 147 debug; past 300 s twice) and `USDRenderMoonRayLooksTest` (loaded 123 debug / 173 release / 260 fast; one golden 228 s alone) get 900 s entries. The suites' cases were not split: neither has measured per-case data that points at one seam. P7.T3's two fast gates (51274367697, 51291789549) had no ParticleSolverGpuGraph retry, but on heads without the entry; P7.T4 needs a debug gate with it.
- 2026-12-23 — P10.T1 cause (consultant, opus; `.local/tmp/m906-p10t1-diagnosis.md`): product work, not noise. `floatPane` reparents the pane into a new top-level, which destroys the scene view's and the hidden 2D viewer's GL contexts (the scene view's release takes the stage lock, blocking if the sync worker holds it), and `show()` then builds a new context and paints synchronously, running the unthreaded scene render and overlays on the main thread before the window is on screen. No event pump inside the call. Fix in progress: skip the scene paint until the window is exposed, and never block on the stage lock in the release (engines to the graveyard). `AA_ShareOpenGLContexts` (no context loss on reparent) is an architecture call left out.
- 2026-12-23 — P10.T1 fix (code 200f27dc2d): `SceneViewport::paintEvent` skips a paint while its window is not exposed (calls `update()`, no `paintGL`, so no presented/shown/synced flag flips; `grabFramebuffer` still draws), and `releaseGLRetiringEngines` try-locks the stage mutex, leaving held engines to the graveyard while `releaseHeldGL` still runs under the dying context. Budget unchanged. Fast GUI gate running: m709 and m224 ×10 each, plus m172, m336 and scene_viewer_budget.
- 2026-12-23 — P9.T1 release repeat on the fix (9129464010): `--repeat-test NatronUtilityGoldenTest:20 --repeat-parallel 8`, run 51289600973: passed 20 of 20; `TexturedSubdivisionGpu` 30-53 s, no "made no progress". Full ctest: only retry `USDRenderMoonRayTest` (M908's). Debug repeat on the branch next.
- 2026-12-23 — P7.T1 debug: `--repeat-test RenderIsolation:30 --repeat-parallel 8` on main, run 51289847183: passed 30 of 30. With release 30/30, **P7.T1 done**: the recorded failures predate main 93424c738d and do not reproduce on it. That run's ctest (main, debug) had retry-only passes for `NatronUtilityGoldenTest` (P9.T1's fix not on main), `NatronUtilityLights` (Timeout 302.6 s on main; 80 s on the branch with P3.T1, where 3 × 80 < 300 holds), `SceneGizmoDragTest` (third report: new P11.T1) and `USDRenderMoonRayTest` (M908's).
- 2026-12-23 — Inbox entries folded: M887 PR CI 51221048147 `SceneGizmoDragTest` retry (P11.T1's evidence); F33 PR CI 51198126321 release link signal 9 (M916's evidence) and its debug MoonRay abort (M908's).
- 2026-12-23 — P11.T1 cause and fix (code 0a9f4114a4): test-side. `hitTestTransformHandles` only try-locks the stage mutex and answers -1 when a writer holds it (real presses pass `busy` and are deferred), while `showScene()` waited only for `isSceneSynced()`, which ignores the draw policy's pending match and the load thread's commit (exclusive lock) that follow the sync. `showScene()` now also waits for `!isDrawPolicyPending()` and `!hasOutstandingStageLoads()` (30 s guard), and the drag case checks `busy` so a recurrence says whether it was contention. Verify: debug `--tests` gate with `--repeat-test SceneGizmoDragTest:50 --repeat-parallel 8`; the same debug gate is P7.T4's debug gate with the Looks timeout in.
- 2026-12-23 — P7.T6 reproduced: `--repeat-test USDRenderNodeTest:30 --repeat-parallel 8 --repeat-env NATRON_TEST_PROBE=1` on main, release run 51290679003: 0 of 30 passed. 14 iterations SIGSEGV (10 in `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`, 3 in `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory`); the rest fail those two cases at USDRender_Test.cpp:5990/:6050 "the render did not converge in 60 s" (100-118 s per case). Logs kept in `.local/tmp/m906-p7t6/`. The same repeat on the branch head (0a9f4114a4, with P7.T2's teardown drain) is running, and an opus implementer is diagnosing from the logs.
- 2026-12-23 — P7.T6 cause and fix (code 43a12e0fd8; opus implementer from the kept logs): two product bugs and a short wait. (1) Crash: the Utility delegate's GPU-executor build thread (compiling kernels in lavapipe) was not registered with `GpuContext`, so after a test gave up its `~GpuContext` destroyed the device mid-compile (`lvp_CreateComputePipelines`). (2) `dropGpuExecutor()` joined that compile while holding the engine lifecycle lock, so an engine drop or Free GPU Memory blocked for the whole compile and the next render's `newEngine` stalled on the lock. (3) "did not converge in 60 s" is the first convergence on a fresh device recompiling every kernel at the refine worker's nice 10 beside 8 loaded processes (the one-shot sibling averages 75 s): too short, not a stall. Fix: `dropGpuExecutor()` detaches an unfinished compile (the thread releases what it built and its runtime hold when done; kernels stay in the device cache); these threads are counted per runtime and a `GpuContext` teardown waits 2 s for them, then keeps the runtime alive, as warm-ups are; the phase object is shared with the thread. `convergedFrame` waits while the render progresses (kernel builds, samples, frames, restarts): 240 s with no progress or 480 s overall. New regression `NatronUtilityRender.AParamGoingWhileItsExecutorCompilesNeitherWaitsForItNorLetsTheRuntimeGoUnderIt`; `USDRenderNodeTest 900` (three GPU cases total ~280 s under load). Open: a compile still running at process exit is not waited for (as warm-ups); a device lost mid-compile recovers only after it ends.
- 2026-12-23 — P7.T2 verify on the fix (3074183711): `--repeat-test GeoWrangleGpuTest:30 --repeat-parallel 8`, release run 51296801567: passed 30 of 30; full ctest 1585 green, only retry `USDRenderMoonRayTest` (M908's). Fast gate 2 also had no GeoWrangleGpu failure. **P7.T2 done.**
- 2026-12-23 — P10 fast GUI gate on 43a12e0fd8 (m709 and m224 ×10 each): every copy failed. m709: floatPane 120.5 ms in all ten (not noise). m224: "the viewer is dark before the stroke" and "nothing is drawn under the pen", a single grey (61) pixel at the stroke start. m172, m336 and scene_viewer_budget passed. Consultant (opus): m224 is a 2D-viewer script, so 200f27dc2d cannot touch it; 1f31cd8e3e paused the viewer before the cleared render landed and then polled a paused viewer, turning a flake into a certainty. m709's 120.5 ms is not explained by 200f27dc2d (it can only remove work on a CPU runner); likeliest cost is Qt rebuilding both GL contexts in `show()` on llvmpipe, unmeasured. Code c61d1edd5a: m224 polls for a dark interior before pausing, then checks once, sampling away from the stroke ends; an opt-in `NATRON_FLOAT_PANE_TRACE=1` step trace (`Gui/FloatPaneTrace.h`) in floatPane, FloatingWidget::setWidget, SceneViewport release/init/paint and ViewerGL init, which m709 turns on and prints on a budget failure. A main baseline of both scripts (scratch worktree `m906-main-gui`) is running.
- 2026-12-23 — P9.T1 debug repeat on the fix (9129464010): `--repeat-test NatronUtilityGoldenTest:20 --repeat-parallel 4`, run 51308118203: passed 20 of 20 (`TexturedSubdivisionGpu` 14-25 s); full debug ctest 1585 green, only retry `USDRenderMoonRayTest` (M908's). With release 20/20 and both fast gates free of a Golden retry, **P9.T1 done**.
- 2026-12-23 — P10 main baseline (main 332805e060, fast GUI run 51318449768, m709 and m224 ×3; artifacts `.local/tmp/m906-gui-main-baseline/`): every copy failed on main too. m709: floatPane 169.5 ms (the branch's 120.5 ms is lower). m224: the same two eraser checks with the grey 61 pixel, under main's original single check. So both are deterministic on current main, not load flakes and not caused by the branch; recent main merges made them fail every time.
- 2026-12-23 — P10 traced fast GUI run on c61d1edd5a (run 51319132834, m709 and m224 ×3; artifacts `.local/tmp/m906-gui-fast2-trace/`): **m224 passed 3 of 3** (22 checks each) with the pre-pause poll. m709 failed 3 of 3 at 159.2 ms; trace inside one call: closeSplitterAndMoveOtherSplitToParent 46.2 ms, reparent 55.2 ms (our releaseGLResources only 6.6 ms of it), show 57.1 ms (scene paint skipped, initializeGL 0.02 ms), the rest under 1 ms. So the cost is Qt widget/GL work in all three spans, not the scene paint. Consultant hunting the main regression (40-94 ms historically, 169.5 ms on main now).
- 2026-12-23 — P11.T1 debug gate on 0a9f4114a4 (run 51310378541): `--repeat-test SceneGizmoDragTest:50 --repeat-parallel 8` passed 45 of 50. The hit test now finds the arrow, but in 5 the drag applied no edit (SceneGizmo_Test.cpp:803 translate 0, :807 history 0); logs in `.local/tmp/m906-p11t1/`. Second fix in progress (deferred press vs. the synthetic drag). The gate's ctest shard 2 was killed with exit 137 at 640 of 793 (runner kill, not a test); shard 1 was 793 green. P7.T4's debug check reruns with the next debug gate.
- 2026-12-23 — P7.T6 baseline on the branch before its fix (0a9f4114a4, with P7.T2's drain and P9.T1's phases), release run 51315234986: 1 of 30 passed (10 signal-11 iterations, 19 failed the same two cases). So the earlier branch fixes do not cover it; the repeat on 43a12e0fd8 decides.
- 2026-12-23 — m709 history (scout over ~830 remote-build runs since 12-09; 31 GUI jobs carry the line): 40-85 ms through 12-16 03:37 (one 113 ms fail on 12-14), then 82-170 ms with frequent fails from 12-22 03:47; no data between. The slowdown landed on main between 12-16 and 12-22; candidates by area: M86 - GL Context Cleanup (aa59091c1a), M734 - Viewer Camera Controls (2c2bd159d6), M628 - Texture Budget For Small Devices (6ecd7bd178), F25 Overlay Flow (be42d177da), M363 Geometry Display Extras (7ae33de55f). A bisect needs GUI builds at 12-16/12-18/12-20 main commits; held until the move-once result is in.
- 2026-12-23 — P11.T1 second cause and fix (code 76615dc540): a product bug. When `beginHandleDrag` finds the stage held it sets `pressOwedHandle` and the press falls through to the default left-drag binding (Marquee), so a fast press-drag-release under load ended as a marquee selection, and `serviceDeferredInput` never turned a deferred press into a drag. Now deferred selections keep the release position and modifiers; an owed press on a handle replays as begin, drag to the release point, end (one undoable edit), waiting for the next wake if the stage is still held; otherwise selection proceeds as before. Test hook `SceneViewportRenderer::holdStageForTests`; new regression `ADragPressedWhileTheStageIsHeldIsStillOneEdit`; the drag tests wait for the edit (`waitForEdits`, 30 s guard). Left alone: a Ctrl+left owed press in presets where Ctrl+left tumbles still tumbles.
- 2026-12-23 — P10.T1 move-once (code e856b3764d): fast GUI run 51331614539: m709 passed 3 of 3 (last 83.3 ms: reparent 41.2, splitter collapse 1.0 (was 46.2), show 40.6); m172, m336, m16_project_layout, m146_panel_viewer_slot, m710_stale_cue_hud, m56_visual, scene_viewer_budget and m224 all passed. The 10-pass release and fast runs (m709 and m224 ×10) are next.
- 2026-12-23 — P7.T6 verify on the fix (43a12e0fd8): `--repeat-test USDRenderNodeTest:30 --repeat-parallel 8`, release run 51317326418: passed 30 of 30, no crash (main 0/30, branch before the fix 1/30). Under 8-way load the two progressive cases took 99-261 s (lost-GPU recover) and 54-174 s (Free GPU Memory), so their first convergence is still slow on a fresh device; the progress-based wait covers it. Full ctest 1585 green, only retry `USDRenderMoonRayTest` (M908's). **P7.T6 done.**
- 2026-12-23 — P10.T4 split out as follow-up row M1012 - USD Light Link Script Row Waits: M567 - USD Light Linking is done on the F38 branch, not main, so `usd_lightlink.py` is still not on main. Tag for F38 requested via the inbox. P10.T3 was split out as M1010 on 2026-12-22.
- 2026-12-23 — P10 10-copy fast GUI run on 76615dc540 (artifacts `.local/tmp/m906-gui10-fast/`): **m224 passed 10 of 10**. m709 failed 10 of 10 at about 120 ms (last: embed 69.3, collapse 1.3, show 48.5 ms) against 83 ms (embed 41, show 41) three times in the previous run: what is left is Qt's reparent and new-window/context work, and it swings 80-120 ms between runners. m699 failed once: "every repaint takes under 100 ms while the section is held (longest 234.4 ms)". A main baseline of m699 and m709 from main's AppImage (`--from-run 51318449768`) is running to tell whether m699's repaint is the branch's.
- 2026-12-23 — m699 and m709 against existing AppImages (no build): main (`--from-run 51318449768`, run 51344397240): m699 3 of 3 passed (longest repaint 54.8 ms), m709 3 of 3 failed (145.0 ms). Branch 76615dc540 (`--from-run 51337673179`, run 51345141340): m699 6 of 6 passed, so the single 234 ms repaint in the 10-copy run was a one-off, not a branch regression.
- 2026-12-23 — P10.T2 negative control, first try (scratch `ne4/m906-negctl-p10`, run 51340170831): m224 still passed 2 of 2 with the poll removed and a 300 ms delay in `ViewerGL::redraw()`, because the phase still slept `SETTLE_MS` (300 ms) between the clear and the pause, so the delayed picture landed in time. Second try pauses straight after the clear (the shape of the original failure).
- 2026-12-23 — P8.T1 negative controls (scratch `ne4/m906-negctl-p8`, deleted; nothing merged). First try 51340171182 did not compile (`LitRender render(std::string(kBlueDome))` read as a function declaration); second try 6cd5cfd345, fast run 51343981598, `--ctest-regex 'NatronUtilityLights|RotoPaintDirectComposite'`: `NatronUtilityLights.RaysThatMissShowTheDomeBesideGeometry` with the ball removed FAILED, and the radius-1 copy `RaysThatMissShowTheDomeBesideGeometryRadiusOne` FAILED; `RotoPaintDirectCompositeTest` with a 20-minute sleep in `InputDepthsAndComponentsMatchTheNodePath` hit its ctest Timeout, and the uploaded `ctest-logs/stall-shard1/Tests-28599.log` holds the watchdog line naming that case ("still running 525 s after the process started") and its stack (`clock_nanosleep`); copies in `.local/tmp/m906-p8-negctl/`. **P8.T1 done.**
- 2026-12-23 — P10 10-copy release GUI run on 76615dc540: m224 passed 10 of 10 (with the fast run, 20 of 20: **P10.T2's repeat bar met**); m709 failed 10 of 10 at about 103 ms (embed 54.4, show 46.6 ms); m172, m16_project_layout and m699 passed.
- 2026-12-23 — P10.T2 negative control, second try (run 51347285200, pause straight after the clear, 300 ms delay in `ViewerGL::redraw()`): m224 still passed 2 of 2, the viewer black at the pre-stroke check, so a repaint delay does not reproduce the grey picture. A third try moves the delay to where the render result lands, before the texture upload.
- 2026-12-23 — **m709 floatPane budget (user decision):** keep the product fixes and set the floatPane budget to 175 ms on CI runners, without another round of benches; it should be fine on real machines at that level. Only the floatPane check changes; the main-thread gap and timer checks keep 100 ms. Measured before the decision: branch 83-120 ms (fast) and 103 ms (release), main 145-170 ms.
- 2026-12-23 — m709 budget committed (5bf0256c48, milestone/m906-gate-flakes-round-2): `FLOAT_PANE_BUDGET_MS = 175.0` for the floatPane check only. Verifying with m709 ×10 against the existing branch AppImages, GUI-only (`--from-run 51337667557` release, `--from-run 51337673179` fast, `--gui-ref` 5bf0256c48).
- 2026-12-23 — P11.T1 part 2 verify (76615dc540), debug run 51335514194, `--repeat-test SceneGizmoDragTest:50 --repeat-parallel 8`: **failed 10 of 50** (part 1 alone was 5 of 50). The new `ADragPressedWhileTheStageIsHeldIsStillOneEdit` failed 7 times with 0 edits after the 30 s wait (`SceneGizmo_Test.cpp:877/880`); `DraggingAnArrowSetsTranslateAsOneUndoableEdit` failed 3 times, 0 edits (`:818/822`). Logs in `.local/tmp/m906-p11t1-v2/`. Full ctest otherwise green, retry-only passes for SceneGizmoDragTest, `RotoHoverSpeed24PointsEmptySpace` and `USDRenderMoonRayTest` (M908's). P7.T4 debug check: `USDRenderMoonRayLooksTest` passed in 204.4 s, under its 900 s timeout. Sent to an opus fixer.
- 2026-12-23 — P7.T4 verify: the debug run 51335514194 on a head with the 900 s entry ran `USDRenderMoonRayLooksTest` in 204.4 s (4.4× margin). Serial times and the core location are recorded above. **P7.T4 done.**
- 2026-12-23 — P10.T1 verify on 5bf0256c48 (175 ms floatPane budget), GUI-only against the branch AppImages: release run 51355036995 m709 passed 10 of 10, fast run 51355043526 passed 10 of 10 (last copies 89.9 and 115.3 ms). The main slowdown between 12-16 and 12-22 was not bisected: the user chose the budget instead. **P10.T1 done.**
- 2026-12-23 — P11.T1 part 3 (code bb3dd53148): the deferred press was replayed only when the lock holder announced its end, and several holders never do (readers that ignore the waiting-edit flag, e.g. `computeFrameBounds`, `countCommittedStageLoads`; the worker's stage-edit path and SceneWriteBarrier writes, which only post `update()`, never painted on the unexposed test widget). New `SceneViewportRenderer::wakeWhenStageFree()`: one helper thread waits for the lock as an edit does and then runs the read-ended callback that replays the input; armed when a press can't find its handle, when a replayed handle press finds the stage busy, while a busy press is held, and while a drag end waits to be written. Pick-only deferrals are not armed (a pick can be busy for engine reasons and would loop). Test side: `waitForDeferredInput()` waits on new `SceneViewport::hasDeferredInput()`, failures print the deferred-click count, last outcome and dragged handle. Side effect: while the helper waits it counts as a waiting edit, so a long background frame yields at its next pass. Verifying: debug `--tests` + `SceneGizmoDragTest:50`, and a fast GUI run of the scene scripts (m699 ×3, scene_viewer_budget, m709, m336, m172, m56).
- 2026-12-23 — P10.T2 negative control, third try (run 51355125807: no poll, pause straight after the clear, 300 ms sleep on the render thread before `notifyFrameProduced` in `OutputSchedulerThread.cpp`): the eraser check still saw a black viewer (2 of 2); the delay broke a different check instead ("[multi-stroke-off] each stroke is its own item", 5 items for 6 strokes). Three synthetic delays (repaint, settle removed, render hand-off) did not bring back the grey (61,61,61) picture, so the original failure came from a path none of them touch (likely a cache-hit or display-scheduler frame, which go to the viewer on the main thread). **Deviation from verify:** no failing negative control; P10.T2 is closed on the 20 of 20 repeats (release and fast) plus the fix's failure image (`_not_dark.png`) and pixel report, which will show the source if it recurs. Scratch branches deleted. **P10.T2 done.**
- 2026-12-23 — Fast GUI run on bb3dd53148 (run 51357791722): m699 3 of 3, scene_viewer_budget, m709, m336, m172 and m56 all passed: the stage-free helper broke none of the scene GUI scripts.
- 2026-12-23 — P11.T1 part 3 verify (bb3dd53148), debug run 51357783800, `SceneGizmoDragTest:50 --repeat-parallel 8`: **49 of 50** (was 40). No zero-edit failures left. The one failure (iter 38, `.local/tmp/m906-p11t1-v3/`) is the part-1 hit test before the drag: -1 with `busy` true (`:819/:820`), a background reader holding the stage after `showScene()`. The test now retries the try-lock hit test while it reports busy (bounded 30 s). Full ctest green apart from retry-only passes: `USDRenderMoonRayTest` (M908's) and `Backends/NatronUtilityCancelLatencyMeshes`, which hit 300 s under the repeat load (cases 28-31 s each) and took 164.5 s alone; it gets a 900 s entry (3 × serial).
- 2026-12-23 — Hit-test retry and CancelLatencyMeshes 900 s (code 4c2b4dce0f). Verifying: debug `--tests` + `SceneGizmoDragTest:50`.
- 2026-12-23 — PR #776 review round 1 (Claude Opus; Codex quota exhausted until 2026-12-26): 12 findings posted (review 6483126489), 10 fixed in 7f57cfd0d4, 2 declined (900 s is the single long-suite tier; `setWidget`'s guard is not a duplicate). Fixes: the stage-free wake thread stops and joins in `ClosedView::~ClosedView` before `imp.reset()`; the test hold goes through `lockExclusive()` and lets go without announcing, and the held-stage test asserts the wake count rose; an owed drag end keeps the release's modifiers; a skipped unexposed paint repaints on Expose (event filter) instead of re-queueing `update()`; the 300 s stoppable-wait hang threshold applies only to CPU Vulkan devices (lavapipe); `test.sh` writes `core_pattern` only when `GITHUB_ACTIONS=true` and restores it on exit; `FloatPaneTrace` re-reads the env until set; `NatronUtilityGpuPhase` holds cut to 400 ms (600 ms slack each). Main merged (74a2fd82cb). Stale gate 51381831098 cancelled. Verifying: debug `--tests` + `SceneGizmoDragTest:50`, fast GUI (m699 ×2, scene_viewer_budget, m709 ×3, m336, m172, m56, m16, m146, m224).
- 2026-12-23 — Fast GUI on 74a2fd82cb (review fixes + main), run 51385356419: all 12 scripts passed (m699 ×2, scene_viewer_budget, m709 ×3, m336, m172, m56, m16, m146, m224).
- 2026-12-23 — P11.T1 verify on 74a2fd82cb (review fixes + main), debug run 51385346984, `SceneGizmoDragTest:50 --repeat-parallel 8`: **50 of 50**, zero FAILED lines. Full ctest 1615 green, only retry `USDRenderMoonRayTest` (M908's). **P11.T1 done.**
- 2026-12-23 — Inbox applied (entries naming M906): retry-only passes of `ParticleSolverGpuGraphTest` (PR CI 51256166177; covered by P7.T3's 900 s entry), `NatronUtilityGoldenTest` (51256166177, 51251690194; P9.T1), `SceneGizmoDragTest` (51251690194; P11.T1), `USDRenderNodeTest.FreeGpuMemory…` (51265965594; P7.T6), `USDRenderMoonRayLooksTest` (51256166177; P7.T4) are all on runs without this branch's fixes; recorded and removed. `USDRenderMoonRayTest.ARefiningRequestReturnsEachNewImage` (51259897417) was an engine bug fixed in 92223a8fc7 on M755's lane; removed, watch only. Nightly 51029321573's deep-fog failures predate M958's fix (5f4888601b), so per the watch rule nothing is sent to M958's owner; removed. The `AbortOfALargeFrameReturnsPromptly` / `AnAbortedDeepRenderReturnsWithinASecond` / generic `USDRenderMoonRayTest` retry reports are M908 - MoonRay First Pass Blocks Cancel's (Scope Out); their refs were changed to M908.
- 2026-12-23 — Inbox applied, second pass: more retry-only `NatronUtilityGoldenTest` (incl. `TexturedSubdivisionGpu`), `NatronUtilityRasterPart4`, `ParticleSolverGpuGraphTest`, `USDRenderMoonRayLooksTest` and `USDRenderNodeTest` reports (runs 51373117688, 51367937989, 51265965594, 51270670795, 51252882090, 51402972817), all on branches without this milestone's fixes; M893's gate 51367937989 had `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` fail twice, matching main's 0 of 30 before P7.T6. Recorded and removed. `USDRenderMoonRayTest` retries (51354787610, 51373117688) and the deep fog retry in 51402972817 (`OpacityOnlyGivesFogTheCoverageOfFull`, branch base unknown) are not this milestone's; entries naming M906 and M908 now name M908 only. The F33 report's release link OOM (51252882090) is M916 - Tests Link Runner OOM's evidence.
- 2026-12-23: P3.T3 closed — PR CI 51412980087 on 1455e158c4 green on debug, release and test legs. Lint failed on shellcheck SC2317 (core_pattern trap handler in test.sh); directive added in aff18d33ec on milestone/m906-gate-flakes-round-2.
- 2026-12-23: PR #776 conflicted with main 3c9414dcc5 (F11 - Texture Painting moved SceneViewport to an offscreen GL context with a separate present window). Merged in 43a9a62716 on milestone/m906-gate-flakes-round-2: the unexposed-paint skip (paintOwedOnExpose + Expose filter) dropped, since main's compose() already skips non-presentable windows and an exposed window asks for a new draw; FloatPaneTrace scopes moved to initializeView/compose; wake-when-stage-free and m224/m709 changes kept. Re-verifying: fast gate 51447638630 (17 viewer GUI scripts + SceneGizmoDragTest x50) and PR CI 51447557169.
- 2026-12-23: Inbox flakes reported against this milestone while it shipped (GeoWrangleGpuTest, USDRenderNodeTest lost-GPU recover, WarpChainAbortLatencyTest STMap, NatronUtilityGoldenTest, ParticleSolverGpuGraphTest, NatronUtilityRasterPart4) moved to the follow-up row M1015 - Gate Flakes Round 3 rather than reopening this one; MoonRay retries stay with M908.
- 2026-12-23: Post-merge fast gate 51447638630 (43a9a62716): 16/17 GUI scripts green incl. m709 and m224, SceneGizmoDragTest 50/50 (no FAILED iteration). `scene_viewer_select` failed 2 checks identically on plain main 3c9414dcc5 (3/3), so it is main-side; filed to M907 - Main GUI Script Failures. The dropped expose-paint fix did not regress m709.
- 2026-12-23: Merged as 15c739c11a (PR #776, squash) after PR CI 51447557169 went green on rerun; main had moved by M755 (HydraRenderImpl overlap, merged cleanly).
