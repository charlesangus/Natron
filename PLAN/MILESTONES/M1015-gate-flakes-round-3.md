# M1015 - Gate Flakes Round 3

**Goal:** Stop the ctest cases that keep passing only on retry in other lanes' gates and PR CI, so a green gate means the first try passed.

Stub: elaborate at claim. Follow-up from M906 - Gate Flakes Round 2, which closed the round-2 set; these were reported while it shipped.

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

## Decisions
