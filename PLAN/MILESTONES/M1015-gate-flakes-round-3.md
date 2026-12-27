# M1015 - Gate Flakes Round 3

**Goal:** Stop the ctest cases that keep passing only on retry in other lanes' gates and PR CI, so a green gate means the first try passed.

Follow-up from M906 - Gate Flakes Round 2, which closed the round-2 set; these were reported while it shipped.

## Sightings (2026-12-23)
- M488 - Curve Operators And Curve VOP gate 24 (inbox, MoonRay deep fog and NatronUtilityRasterPart4 timeout): Gate run 51596912974 on milestone/m488-curve-operators: USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull failed in the main pass and again on rerun (shard 1); NatronUtilityRasterPart4 timed out (300 s) and passed on retry (shard 2). Neither touches curve networks.
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed with the case taking 43 s (M791 gate 2, run 51594730040) and 60 s (M792 gate 2, run 51596697719, with `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` at 1.8 s); both heads predate the 5 s bound (PR #782). M908 measured the abort at 1-3 s under load, so a 43-60 s case is something else (the render before the abort, or the session start): check whether it still fails after #782 before acting; the immediate-abort work is M1054 - MoonRay Immediate Abort.
- `USDTexturePaintPrepareTest` (300 s limit) and `USDTexturePaintTest` (600 s) timed out in the main pass of M785 - Viewer Surface Snapping PR CI 51543333103 (debug), passed on rerun at 330 s. Main CI 51478804851 runs them at 193/300 s and 490/600 s, so under debug they sit near their limits: raise the timeouts or slim the tests.
- `GeoWrangleGpuTest` — SEGFAULT on first try, passed on retry: M916 gate 4 (run 51421381317, release); F38 main-sync rerun (run 51399425633); M893 gate 5 (run 51420134262). A real crash, not a timeout: start with a core or stack from the stall log dir.
- `USDRenderNodeTest.AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` (64 s) and `WarpChainAbortLatencyTest.STMapReturnsPromptlyAfterAnAbort` (3.8 s): M890 gate 4 (run 51419018776).
- `USDRenderNodeTest` (case not named): F38 main-sync rerun (run 51399425633).
- `NatronUtilityGoldenTest`, `ParticleSolverGpuGraphTest`, `SceneGizmoDragTest`: M892 PR CI rerun (run 51355176100, d709e5ebd7 — before M906's SceneGizmo fix landed).
- `NatronUtilityRasterPart4` (timeout) and `NatronUtilityGoldenTest`: M488 gates 17/18 (runs 51413589473, 51434324294).
- `RotoHoverSpeed24PointsEmptySpace.EmptySpaceHoverIsCheap` (RotoHoverHitTest_Test.cpp:917, median 6.18 ms against 5 ms, test 103 s): failed once, passed on retry in M906 - Gate Flakes Round 2 debug run 51335514194 (76615dc540, shard 2, 8-way repeat load alongside). A timing check on a loaded debug runner.
- `USDRenderMoonRayLooksTest` — timed out, passed on retry: M779 - USD Light Filters gate (run 51425533803, 409a1382ed). MoonRay, so it may belong to M908 - MoonRay First Pass Blocks Cancel per the note below.
- `NatronUtilityGoldenTest`, `ParticleGpuBirthTest`, `ParticleSolverGpuGraphTest`: retry-only, M893 PR CI (run 51475635536, 079ef3430b).
- `NatronUtilityRasterPart4`: retry-only, M894 gate 2 (run 51489629412, 907fb0ead8).
- GUI script `m404_geo_solver.py`, `[seek]` timing checks on a loaded runner: "kept frame 3 shows within 1 s" took 1.03 s and "GUI thread never stalls for 100 ms" saw 106.0 ms (M873 repro gate, run 51482684504, d95817a128). Its `[edit]` failure was a test race, fixed in the M873 lane.
- `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` (see also M909 - Lavapipe Progressive Utility GPU Free) and `SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit`: retry-only, M779 gate 2 (run 51472111798, ee1d2760b8). Check whether that head had the SceneGizmo fix from M906 - Gate Flakes Round 2.
- MoonRay retries (`USDRenderMoonRayTest`) belong to M908 - MoonRay First Pass Blocks Cancel, not here.

- More non-MoonRay retries (NatronUtilityGoldenTest, NatronUtilityLights, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDRenderNodeTest.FreeGpuMemory…, NatronUtilityRasterPart4): see M908's "Inbox sightings folded in at claim".

## Priority set (log scan of every Test and GUI job, 2026-12-22 to 2026-12-26 11:40 UTC)
Do these first; claim now (user, 2026-12-26). Jobs with a retry-only pass fell from 52% (12-22) to 12% (12-26), and these are most of what is left.
1. `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` (Tests/Scene/LiveTexture_Test.cpp:1398): 14 test jobs since 12-25, the most frequent flake. The stand-in came out 4 px wide instead of 8 (M954 gate 5, run 51607609539), in 7 ms, so it is not a timeout: check which tile supplies the stand-in's size, and whether that depends on render order. It may be a product bug.
2. `USDTexturePaintTest` (600 s) and `USDTexturePaintPrepareTest` (300 s): 12 retries since 12-25. The debug sightings are timeouts on slow runners: slim or split the suites before raising a limit. `UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay` also failed on its own in a fast gate (F45, run 51576283162): check it separately.
3. `m404_geo_solver.py` `[seek]`: a latency regression on main, not a flake (natron-executor-6's inbox entry, refs M873, M1015). The kept frame shows in 1.03-1.06 s against 0.09-0.20 s in mid-December. It failed 7 of 8 GUI runs across 3 branches from 12-24 to 12-26 and was the only failing script in 6 of them. Bisect and fix it; keep the 1 s bound.
4. `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped`: 10 gates failed on both attempts since 12-25. A fairer handoff landed with F52 - Geometry Groups And Cleanup (bc2ac911c8). Only confirm that it holds on heads that contain that commit.

## Phase 1015.1: Deterministic fixes

- [x] M1015.P1.T1 Size an unsized lowest UDIM tile from the lowest sized tile, not the first render to finish
  - files: Engine/Nodes/Scene/LiveTextureStore.cpp (setFormats inserts ~1534-1539, 1764-1767, 1910-1915); Tests/Scene/LiveTexture_Test.cpp (~1398); Tests/Scene/UdimTilesTestEffect.h
  - approach: product bug. `setFormats` (`std::map<setUri, RectI>`) is filled with `insert()`, so the first tile render handled sets the stand-in's size (1002 is 8x4, 1011 is 4x4; 1011 first gives 4 px). Keep (tile, format) per set and keep the lowest-numbered sized tile at all three insert points. Add a test that makes 1011 finish first and asserts 8x4.
  - verify: new and existing LiveTextureUdimTest cases pass; the new case fails with the fix reverted.
  - size: M
- [x] M1015.P1.T2 Split USDTexturePaintTest into parts and slim RequestRacingAStopEndsPrepared
  - files: Tests/Scene/USDTexturePaint_Test.cpp, Tests/Scene/USDTexturePaintPrepare_Test.cpp (~836), Tests/SuiteProperties.cmake (67-68)
  - approach: follow NatronUtilityRasterPart1..4 (`NatronUtilityRaster_Test.cpp:944-947`): empty fixture subclasses USDTexturePaintPart1..3, slow cases spread across parts (StaticCloneFromTheBase 52 s, BufferEraserThenSolid 51 s, RevealThroughCamera 47 s, AnimatedBakeOutput 28 s). RequestRacingAStopEndsPrepared (kRounds = 25, 44-121 s) to ~8 rounds or its own fixture. Drop the 600 s limit for the default, or per-part limits under 600 s.
  - verify: same case count per file (`--gtest_list_tests` diff); each part under 300 s in the gate's ctest log; debug leg of PR CI green first try.
  - size: M
- [x] M1015.P1.T3 UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay waits for the state after the command
  - files: Tests/Scene/USDTexturePaint_Test.cpp (2225-2275, awaitDirectCatchUp ~1921)
  - approach: read the failure in run 51576283162 first. awaitDirectCatchUp waits for `!isBaking() && isDirectSessionPublished`, which can already be true from the previous publish right after undo()/redo(). Wait for the published revision to pass the pre-command one (existing counter, or a test-only one). If the log shows a product race, fix the product and record why.
  - verify: repeat of the case clean (gate --repeat-test or local --gtest_repeat).
  - size: M
  - depends: M1015.P1.T2 (same file)

## Phase 1015.2: Seek regression and confirmation

- [x] M1015.P2.T1 Find the commit that slowed m404 [seek], fix it, keep the 1 s bound
  - files: Tests/gui/m404_geo_solver.py (253-279), Engine/Nodes/Loop/GeoSolverEnd.cpp, Engine/EffectInstance.cpp (abortIfSuperseded), Engine/EffectInstanceRenderGeometry.cpp, Gui/SceneViewport.cpp
  - approach: 1.03-1.06 s is the `until` expiring: the kept frame waits behind the superseded frame-500 solve. Bisect with existing AppImages first: run `.local/tmp/tools/gui-local.sh <wt> Tests/gui/m404_geo_solver.py <AppImage>` with NATRON_TEST_SEEK_TIMEOUT_S=30 on dated AppImages (build/appimages, other lanes' build/remote), comparing latency between AppImages rather than against 1 s (this host is slow); 3 runs each. Candidates in order: 28a7f65200 M636 - For-Each Loop Thread Scaling (12-22, one-use contexts skip action caches), 15c739c11a M906 - Gate Flakes Round 2 (SceneViewport wake thread), 5295b819b7 M633, 5d70624d20 M515. Local release builds in natron-dev only if no AppImage brackets the change.
  - verify: the gate's [seek] NOTE shows the kept frame well under 1 s and the check passes.
  - size: L
- [x] M1015.P2.T2 Confirm the F52 fix for GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped
  - files: none (Tests/GeoDisplayMarkers_Test.cpp read only)
  - approach: gate head contains bc2ac911c8; repeat the suite. Change code only if it fails.
  - verify: clean repeat in the gate's ctest-repeat.log.
  - size: S

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test GeoDisplayMarkersTest:20 --gui "Tests/gui/m404_geo_solver.py"` (build.sh takes one --repeat-test). Normal ctest pass green with no retries (LiveTextureUdimTest, USDTexturePaint parts, Prepare), clean repeat, m404 [seek] passing; then PR CI green first try (its debug leg covers the debug timeouts).

## Decisions
- Claimed 2026-12-26 by natron-executor-4 at the planner's request (user, 2026-12-26: claim now). Elaborated with the Priority set only; the older Sightings stay for a later round or split.
- Overlap at claim: Phase 1 files are clear. M1015.P2.T1's candidate files Engine/EffectInstance.cpp (M492 - Image-Driven Warp Providers) and Gui/SceneViewport.cpp (M787 - Align And Distribute) are also in natron-executor-5's doing rows; recheck once the bisect names the file to change.
- M1015.P1.T1 implemented in e6710334ae (milestone/m1015-gate-flakes-round-3); its verify runs in the milestone gate.
- M1015.P1.T2 and M1015.P1.T3 in c881ece81e: USDTexturePaintTest split into Part1..4 (default 300 s), RequestRacingAStopEndsPrepared moved to USDTexturePaintPrepareRace at 12 rounds; the undo case waits on a new getDirectPublishCountForTesting counter (no product race found; failure log not read).
- M1015.P2.T1 bisect bracket (existing AppImages; shas partly inferred): m388 release 0470b0a09b (none of the candidates) → build/appimages m483 7db970994a (+5d70624d20) → m577 release 12e28baab5 (+5295b819b7, +28a7f65200) → f39 release 77323906f1 (same) → m1034 release b38e3fdc0a (+15c739c11a). No AppImage separates 5295b819b7 from 28a7f65200. Run after the host is quiet.
- M1015.P2.T1 bisect (local, NATRON_TEST_SEEK_TIMEOUT_S=30, 3 runs each): m388/m483/m577/f39 show the kept frame in 0.29-0.82 s; m1034 (b38e3fdc0a) never shows it within 30 s. So it is not a slowdown: since main 7e1d2a176b..b38e3fdc0a the kept frame does not show while the jump solves. Window: M324 1fc163e2ff, F39 92cb989b06, F11 3c9414dcc5, M755 618d43ff78, M906 15c739c11a, M952 57319e73bf. Logs in .local/tmp/m1015-bisect.
- M1015.P2.T1 culprit (consultant): F11 - Texture Painting 3c9414dcc5, the same-payload dedup at the top of SceneViewport::setScene skips requestSync on a seek back to a kept frame, so natronSceneSyncedAtMs never moves. M906 and the rest of the window are ruled out. Fix: a frame-moved flag set in setFrame, cleared in requestSync, required clear by the dedup. M787 - Align And Distribute's SceneViewport work (arrange actions, menus) is in other regions: no conflicting overlap.
- M1015.P2.T1 fixed in a226fdb714; the probe on the m1034 build showed no sync requested across the seek-back (52 → 52), confirming the dedup. Gate 1: run 51993998431.
- M1015 gate 1 (run 51993998431, a226fdb714): ctest 1753/1753 first try (LiveTextureUdimTest, USDTexturePaintPart1-4 26-28 s, Prepare 21 s, PrepareRace 8 s), GeoDisplayMarkersTest 20/20 repeats, m404 152/153: [seek] kept frame 0.12 s (fixed); only '[seek] GUI thread never stalls for 100 ms' failed at 119.4 ms. That stall predates the fix (106 ms on M873's repro) and local runs under equal load match a pre-F11 build, so it is deferred to follow-up row M1111 - m404 Seek GUI Stall. Gate accepted with that one timing check.
- Review round 1 (PR #845, Claude; 1M 2L 1N): the lowest-tile test now orders its renders by construction, and the undo test's first redo waits past the earlier publish (b520b22e82). Declined: narrowing the frame flag to 'frame moved while a sync is pending' (under F11 the jump itself was skipped, so nothing is pending at the seek-back; syncing on a frame change is the pre-F11 behaviour), and odd race offsets. The test-only fixes are verified by PR CI, with no separate gate.
- Merged as 4aae2a700f (PR #845). PR CI 52027985802 green on the first try: 1753/1753, debug USDTexturePaint parts 110-154 s.
