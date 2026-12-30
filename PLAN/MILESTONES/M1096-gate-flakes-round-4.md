# M1096 - Gate Flakes Round 4


Fix the tests that still pass only on retry once M1015 - Gate Flakes Round 3 has dealt with the most frequent ones. Start with a scan of the CI logs since M1015 merged and work only on what still fails; then take the older entries in M1015's `## Sightings`, which it left for a later round.

Follow-up of M1015 - Gate Flakes Round 3 (merged 4aae2a700f).

Acceptance sketch:
- Every sighting below is fixed, shown gone by the log scan, or moved to a named milestone.
- A week of gates and PR CI shows no retry-only pass from this list.

## Sightings (inbox, 2026-12-24 to 2026-12-26)

Crashes and wrong results, look at these first:
- `NatronUtilityPointsScene.PerPointDisplayColorIsAColorPerPoint`: signal 11 with TBB `cancel_group_execution` on the stack, then the shard died with exit 137 (M738 gate, run 51752528876, 222a04b4aa, which already has the link OOM fix).
- A ctest shard killed with exit 137 and no result line: M899 gate 3, run 51594765313. Find out whether memory ran out in the tests, as M916 fixed only the link.
- `Backends/NatronUtilityAovFilm`: runs 51510649104 and 51741381401.
- `CurveNetCookSchedulerTest` (failing case not captured): M487 gate 9, run 51782016387.
- `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3517): M478 gate, run 51496740466. M994 - MoonRay Deep Matches Beauty Behind Fog is close by.
- `USDRenderMoonRayMtlxSurfacesTest.GoldenGltfRendersAtDefaultsAndPerLobe` fails only while recording goldens (USDRenderMoonRayMtlx_Test.cpp:747), and that recording rewrote 87 USDRender goldens: M294 gate 25, run 51695666510.

Timing and load:
- `RenderIsolation.LoweringParallelRendersMidRenderFinishes`: runs 51519678150, 51772608607, 51879751360 and 51903437228. The most frequent one here.
- `Filters/NativeTransformGpuFilterTest`, 300 s limit in debug: runs 51679707947, 51836313565 and 51862215808.
- `ParticleGpuBirthTest`, 300 s limit in debug: runs 51679769304, 51679773634 and 51828983029.
- `ParticleSolverGpuGraphTest`: runs 51529246786, 51767213754 and 51828983029.
- `WarpChainAbortLatencyTest.SplineWarpReturnsPromptlyAfterAnAbort` (3489 ms): run 51862027617. The STMap case is in M1015's list.
- `LensLookupGpu` and the `NativeZDefocusGpu*` suites (`NativeZDefocusGpuTest`, `NativeZDefocusGpuTracedTest`, `NativeZDefocusGpuWideFftTest`, `NativeZDefocusGpuTileSkipTest`), 300 s limit on lavapipe under parallel load: M294 gates, runs 51903437228, 51917421198 and 51972197416. LensLookupGpu timed out in four gates running. The longer debug build in PR CI makes it worse; slim or split the suites before raising a limit.
- `Backends/NatronUtilityCancelTest`: run 51952625623.
- `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` (Tests/OverlayPointMap_Test.cpp:1286, `released.expired()` false), debug: run 51775449775.
- `ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState`: run 51971128165.
- Watchdog stall logs from processes that passed but exited late, such as LiveSessionPersonalViewerPeerProcess: runs 51695440665 (12) and 51862027617 (11).

GUI scripts:
- `Tests/gui/m600_viewer_playback.py`, 2 of 43 on CI llvmpipe (skipped frames; mean frame 49.7 to 52.0 ms against a 46 ms budget): runs 51640958217 and 51683754827, and the main baseline gate.
- Scripts that read viewer properties right after a selection change can see the frame before it: `natronSceneTransformFrame` is published on paint, `natronSceneSelection` on click. Fixed in `m788_modify_point_instances.py` (96e650b693); check the others.

Still flaking after M1015 - Gate Flakes Round 3 (inbox, 2026-12-27 to 12-29):
- `USDTexturePaintPart2.AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan`, "the render reads what the baker published" expected 0: passed on retry in M1133 - Anchor UAT Round 2 Fixes gate 3 (run 52192100134), M872 - User Knob Sliders And Folding gate 3 (run 52307272566) and M1122 - Asset Cache Restore gate 2 (run 52171986099). None of those branches touch USD texture paint; likely timing between the failed direct paint and the replayed strokes.
- `LiveTextureUdimTest`: passed on retry in M787 - Align And Distribute gate 7 (run 52050766479), the F32 sync gate on 2026-12-26 and M294 - ZDefocus Engine Revisit gate 37 (run 52109118359).

## Scope

**Out:**
- `m404_geo_solver.py` GUI stalls: M1111 - m404 Seek GUI Stall. GeoDisplayMarkersTest: M1015 - Gate Flakes Round 3.
- MoonRay abort timing: every reported head that was checked lacks the 5 s bound (PR #782). The rest is M1054 - MoonRay Immediate Abort.
- `Tests/Tests` link failures with signal 9: fixed by M916 - Tests Link Runner OOM (#783); every reported head that was checked predates it.

## Phase 1096.1: Deterministic fixes

- [x] M1096.P1.T1 RenderIsolation lowers the cap only once a second frame is in flight
  - files: Tests/RenderIsolation_Test.cpp (helper 306-420, test 947-1010)
  - approach: optional predicate on renderWithActionAtFrame; LoweringParallelRendersMidRenderFinishes acts at the first frame >= kActionFrame with getNFramesInFlight() > 1, failing only if none comes before kLastFrame - 1. Keep the EXPECT_GT.
  - verify: the gate's RenderIsolation repeat is clean.
  - size: M
- [x] M1096.P1.T2 ParticleSolverGpuGraph AnAbortDropsTheResidentState counts the resumed upload exactly
  - files: Tests/Native/ParticleSolverGpu_Test.cpp (4302-4360), Engine/Nodes/Particles (ParticleSolverEnd counters)
  - approach: find why the resumed pull adds 1 upload, not 2 (abort after the last frame, counters read before the aborted frame is counted, resumed walk on CPU); read counters after aborter.join(); fix the product if resident state survives the abort.
  - verify: the case passes 200x with --gtest_repeat under load.
  - size: L
- [x] M1096.P1.T3 NatronUtilityCancel AnEditDuringAFrame expects convergence only on the last frame
  - files: Tests/Scene/NatronUtilityCancel_Test.cpp (1328-1353)
  - approach: confirm ProgressiveRender may publish unconverged frames when slow; if so keep the colour check per frame and expect converged only on frames.back().
  - verify: PR CI green first try.
  - size: M
- [x] M1096.P1.T4 Stack for the NatronUtilityPointsScene SIGSEGV and the exit-137 shard
  - files: Tests/Scene/NatronUtilityPoints_Test.cpp, the product file the stack names
  - approach: download run 51752528876's ctest-logs artifact (stall-shard*), and 51594765313's if present; read the stack and memory before changing anything; stop and report if unusable.
  - verify: cause written to Decisions; any fix covered by the gate's ctest pass.
  - size: L

## Phase 1096.2: Timeouts and timing checks

- [x] M1096.P2.T1 Split NatronUtilityAovFilm into parts
  - files: Tests/Scene/NatronUtilityAovs_Test.cpp (481-1228)
  - approach: NatronUtilityRasterPart1..4 pattern; ~100 s per part.
  - verify: same case count; each part under 150 s in the gate.
  - size: M
- [x] M1096.P2.T2 Slim ParticleGpuBirthTest and split NativeTransformGpuFilterTest
  - files: Tests/Native/ParticleSolverGpu_Test.cpp (5087-5500), Tests/Native/NativeTransformGpu_Test.cpp (657)
  - approach: smaller point counts or a shared device for Birth; transform filters instantiated as two ranges; raise no limits.
  - verify: PR CI debug leg under 150 s per suite.
  - size: M
  - depends: M1096.P1.T2 (same file)
- [x] M1096.P2.T3 Fair hover and photo-filter timing checks on a loaded runner
  - files: Tests/RotoHoverHitTest_Test.cpp (~917), the PhotoFilterPerf test, Tests/SuiteProperties.cmake
  - approach: run both serially, or compare against a baseline measured in the same run.
  - verify: the gate's ctest pass.
  - size: M
- [x] M1096.P2.T4 m600 playback budget from the measured paint cost
  - files: Tests/gui/m600_viewer_playback.py (360-451)
  - approach: derive the budget from an unpaced pass in the same run; keep the no-skip check strict on hardware that keeps up.
  - verify: the gate's GUI run is green.
  - size: M
- [x] M1096.P2.T5 GUI scripts wait after a selection change before reading the viewer frame
  - files: Tests/gui scripts using natronSceneTransformFrame / natronSceneSelection
  - approach: apply the wait pattern from 96e650b693 where a read follows a click.
  - verify: the gate's GUI run.
  - size: M
- [x] M1096.P2.T6 Stall dumps of processes that later exit 0 are labelled late-exit
  - files: the watchdog / stall-dump tooling under tools/ci
  - approach: label and leave out of failure counts.
  - verify: the gate's log summary.
  - size: M

## Phase 1096.3: Texture paint flakes left after M1015

- [x] M1096.P3.T1 USDTexturePaintPart2 failed direct paint vs replayed strokes
  - files: Tests/USDTexturePaint*_Test.cpp, the texture paint baker/replay code it exercises
  - approach: find why "the render reads what the baker published" reads 0 after a failed direct paint whose strokes replay; fix the race in the product if the replay can publish late, else make the test wait on the publish signal rather than a fixed point.
  - verify: syntax-check touched files; the gate's `--repeat-test USDTexturePaintPart2:40` shows 0 failed iterations.
  - size: L
- [x] M1096.P3.T2 LiveTextureUdimTest still flakes after the UDIM stand-in fix
  - files: Tests/LiveTextureUdim*_Test.cpp and the code it exercises
  - approach: find the remaining timing dependency (M1015 fixed the stand-in); fix the product if it publishes a partial UDIM set, else wait on the real signal.
  - verify: syntax-check touched files; the gate's `--repeat-test LiveTextureUdimTest:40` shows 0 failed iterations.
  - size: L

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test RenderIsolation:40 --repeat-test USDTexturePaintPart2:40 --repeat-test LiveTextureUdimTest:40 --gui "Tests/gui/m600_viewer_playback.py <scripts P2.T5 changes>"`: ctest green first try (AovFilm parts, ParticleSolverGpuGraph, LiveTextureUdim, USDTexturePaint with no retries), clean repeat, GUI green; PR CI first try (debug leg covers the Birth/Transform/Cancel timeouts); then a week of gates with no retry-only pass from this list.

## Decisions
- Claimed 2026-12-27 by natron-executor-4. Log scan (58 Test logs, 12-24 to 12-27; working files .local/tmp/m1096-scan/): no sighting recurred on heads with 4aae2a700f yet (~5 jobs). Left to other milestones: LensLookupGpu / NativeZDefocusGpu* (M294 branch), CurveNetCookSchedulerTest (M490 - Curve Sources From Images), OverlayPointMapTest.ALoadIsPending (F34 - Scene Lens Distortion's branch, natron-executor-4), MoonRay deep opacity (M994), MoonRay abort (M1054), m404 [seek] stall (M1111), step cap (M962). MoonRay MaterialX golden-recording failure filed to the inbox.
- P1.T1 at 59405ef78a.
- P1.T2 at 84c3a9f619: product bug. An abort during a GPU birth-append dispatch surfaced as a recording failure and refuse() marked the node's render hash GPU-refused, so the resumed pull cooked on the CPU. refuse() now returns eFrameSolveStopped when the solver was stopped. P1.T3 at 372beb9621: HydraRenderImpl publishes unconverged refinement passes by design (HydraRenderImpl.cpp ~8432/8538), so only the last collected frame must be converged.
- P1.T4 at 344fc40317: the PointsScene SIGSEGV is a product bug. EmbreeTracer::update committed cached geometry scenes inside a parallel_for whose stack TBB context became their Embree task group's parent; once update() returned, a later cancel walked the freed parent in cancel_group_execution (stack from run 51752528876 stall-shard2, address matched against natron-dev libtbb 12.19). The commits now run under an isolated context owned by the tracer. The exit-137 shards (51752528876 s2, 51594765313 s1) died later in the Cycles/MoonRay stretch (USDRenderCyclesDeepTest, USDRenderCyclesTest, ProgressiveRender, MoonRay geometry settings running together), not in Points; the watchdog logs no memory, so leak vs. pressure is unknown.
- P2.T1 at 971cec429d: NatronUtilityAovFilmPart1..3 (12/12/9 cases, 33 total).
- P2.T2 at a8c30b0062: cases were individually heavy, so both suites split instead of trimmed: ParticleGpuBirthPart1/2 (6+6), NativeTransformGpuFilterTest instantiated as FiltersFirstHalf/FiltersSecondHalf.
- P2.T3 at b4dfb2580f: RotoHoverSpeed24PointsEmptySpace and PhotoFilterPerf (one case each) added to the serial suites; bounds unchanged.
- P2.T4 at 3bc69bdf82: m600 measures the unpaced per-frame draw cost first; when it exceeds the frame interval the budget becomes cost x1.15 + sample and the no-skip check is waived (playback must still keep up with the measured cost); on machines that keep up both checks stay as before.
- P2.T5 at 34453a93e6: natronSceneSelection updates synchronously on click, so only natronSceneTransformFrame reads (published on paint) needed waits: m603_combined_handle, m605_geoedit_transforms, scene_transform_widgets.
- P2.T6 at 9fbf9cc7ff: Tests/TestWatchdog.h renames a passing process's stall dump to <binary>-<pid>.late-exit.log in closeRunLog(); test.sh and build.sh listings skip them. All tasks done; the gate waits for M1122 - Asset Cache Restore to land so its jobs restore assets instead of rebuilding them (runner time).
- 2026-12-29 P3.T1 (f86a501e74, milestone/m1096-gate-flakes-round-4): test-side. The catch-up paint after the failed direct paint publishes pages with syncing=true; isDirectSessionPublished counts them and paintIdle does not wait, so the main-thread render (awaitPaintSync returns at once) replays strokes itself when the sync lands late. Deliberate fallback, not a product race; the test now waits on paintSynced && !isBaking && published (60 s) like its sibling tests.
- 2026-12-29 P3.T2: no change. Both LiveTextureUdimTest sightings (runs 52050766479, 52109118359) are on heads without the M1015 fix 4aae2a700f; later runs pass first time. The repeat leg confirms.
