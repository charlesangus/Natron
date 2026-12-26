# M1096 - Gate Flakes Round 4

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Fix the tests that still pass only on retry once M1015 - Gate Flakes Round 3 has dealt with the most frequent ones. Start with a scan of the CI logs since M1015 merged and work only on what still fails; then take the older entries in M1015's `## Sightings`, which it left for a later round.

Blocked on: M1015 - Gate Flakes Round 3 merging. Its fixes, and the log scan after them, decide which of the sightings below still need work.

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

## Scope

**Out:**
- LiveTextureUdimTest, the USDTexturePaint suites, `m404_geo_solver.py` `[seek]` and GeoDisplayMarkersTest: M1015 - Gate Flakes Round 3.
- MoonRay abort timing: every reported head that was checked lacks the 5 s bound (PR #782). The rest is M1054 - MoonRay Immediate Abort.
- `Tests/Tests` link failures with signal 9: fixed by M916 - Tests Link Runner OOM (#783); every reported head that was checked predates it.
