## Pending

- 2026-12-23 — flake: F11 - Texture Painting release gate rerun (run 51363616289, at bbc58f4d8b): `m709_unthreaded_viewer_close` floatPane 123.7 ms against 100 ms (M983 - Viewer Float Slowdown) and `node_icons_present` on main's iconless USDMaterialSettings and USDRenderGeometrySettings (M981). Also `f11_texture_painting_example` failed for real: F33 - Graph Diff And Merge removed `Effect.setLabel`; fixed on the F11 branch. refs: M983, M981

- 2026-12-23 — flake: F11 - Texture Painting release gate (run 51363616289, at bbc58f4d8b) died linking `Tests/Tests`: `ld terminated with signal 9 [Killed]` (runner OOM; M916 - Tests Link Runner OOM); rerun of the failed job. refs: M916

- **2026-12-23 · flake · refs M906 · from natron-executor-6**
  F39 - Edge Extend Family gate3 (run 51373117688, 77323906f1): `USDRenderMoonRayTest` and `NatronUtilityGoldenTest` passed only on retry.

- **2026-12-23 · flake · refs M906, M908 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g6 (run 51379832119, b0be7ad8d9): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each passed only on retry.

- **2026-12-23 · flake · refs M908, M906** — from natron-executor-8. M892 - Volume Activate, Vector And Precision Ops PR CI (run 51355176100, d709e5ebd7) debug ctest: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed twice (22 s, then 55.8 s); USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond failed once (2.27 s) and passed on retry. Rerunning failed jobs.
- **2026-12-23 · flake · refs M906** — from natron-executor-8. M893 - Volume Look In USDVolumeMaterial gate 2 (run 51367937989, 0ec8d30188): USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory failed after 77 s (also failed its rerun; branch touches no USDRender GPU-memory code); USDRenderNodeTest and NatronUtilityRasterPart4 passed only on retry.
- **2026-12-23 · flake · refs M906, M908 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g5 (run 51345016688, 3c0ba1c2cb): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each passed only on retry.

- **2026-12-23 · flake · refs M906, M916 · from natron-executor-2**
  PR #772 (M1011 - SDF Viewer Display Fixes) CI run 51333088285: the release build died linking with `ld terminated with signal 9`, and the failed jobs were re-run. Debug ctest: `NatronUtilityGoldenTest` passed only on retry.

- **2026-12-23 · flake · refs M812** — from natron-executor-4. `RotoHoverSpeed24PointsEmptySpace.EmptySpaceHoverIsCheap` failed once and passed on retry in M906 - Gate Flakes Round 2's debug run 51335514194 (76615dc540, shard 2, 8-way repeat load alongside): `RotoHoverHitTest_Test.cpp:917`, median 6.18 ms against the 5 ms limit, test took 103 s. Timing check on a loaded debug runner.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M892 - Volume Activate, Vector And Precision Ops gate 6 (run 51310241147, 73c139f20d): `NatronUtilityRasterPart4` passed only on retry.

- 2026-12-23 — flake: F11 - Texture Painting release gate (run 51318715457, at e1ff48da06) failed `m709_unthreaded_viewer_close` floatPane at 126.4 ms against 100 ms (M983 - Viewer Float Slowdown) and `node_icons_present` on main's iconless USDMaterialSettings and USDRenderGeometrySettings (M981). refs: M983, M981

- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g4 (run 51326824742, 4114c603d9): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, including its rerun. The lane's own failures in that gate (ProgressiveRender same-pixels, GUI convergence) are being fixed in the lane.

- **2026-12-23 · change-request · refs M1012, F38** — from natron-executor-4. Tag follow-up row M1012 - USD Light Link Script Row Waits with Feature F38 (its script, `Tests/gui/usd_lightlink.py`, lives only on the F38 branch) and set its Epic to match M567 - USD Light Linking (E27); Deps `-`.

- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M1011 - SDF Viewer Display Fixes gate g8 (4f4642c805): `USDRenderMoonRayTest` and `USDRenderMoonRayDeepTest` passed only on retry.

- **2026-12-23 · test failure · refs M575 · from natron-executor-6**
  M575 - USD Restructure And Graft gate3 (run 51299782029, 10a4a6ee02): `USDGraftTest` (USDGraft_Test.cpp:763/765/767 frame values, :946 Keep Position world match) and `USDRestructureTest` (:836) failed, including the rerun; GUI `usd_restructure_graft.py` 101/102 ("the node graph is on screen"). Lane regressions from the review fixes; a fixer is on it in the lane.

- **2026-12-23 · flake · refs M908, M906 · from natron-executor-2**
  M755 - MoonRay Image-Driven Refinement gate g3 (run 51298137846, ae97f4b4ce): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed in shard 2 and on its rerun, and in 1 of 10 repeat iterations (78 s). `NatronUtilityRasterPart4` timed out (300 s) and passed on retry.

- **2026-12-23 · flake · refs M906 · from natron-executor-2**
  M1011 - SDF Viewer Display Fixes gate g7 (run 51292457279, fe6ac891ea): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed twice, including the rerun (49 s abort). `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (2000 ms) and passed on retry. Neither test touches M1011's files.
- **2026-12-23 · test failure · refs M1011 · from natron-executor-2**
  Same gate: `GeoVDBDisplayMesh` hit the 300 s ctest timeout in the lane's new `LargeLevelSetMeshesAtTheAdaptivityAsked` (stack in geoMeshVDBForDisplay memmove). A fixer is on it in the lane.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers PR CI rerun (run 51251690194): retry-only passes for `NatronUtilityGoldenTest`, `SceneGizmoDragTest` and `USDRenderMoonRayTest`.

### 2026-12-23T11:00 — flakes: four tests passed only on retry in PR #766 CI (debug)
- kind: change-request
- refs: M906
- from: natron-executor-2 (M222 - User Control Of GPU Placement, PR CI run 51256166177, 7b46d357c0)
- body: In the debug ctest leg, 4 of 1583 tests failed the first attempt and passed on retry: ParticleSolverGpuGraphTest, NatronUtilityGoldenTest, USDRenderMoonRayLooksTest and USDRenderMoonRayTest. The lane changes GPU placement and region fallback (GpuPlacement.cpp, RenderScheduler.cpp). Of the four, ParticleSolverGpuGraphTest is the one that could touch it: check whether its first failure involves placement. The other three are known MoonRay and golden flakes.

### 2026-12-23T09:30 — flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly
- kind: change-request
- refs: M906
- from: natron-executor-2 (M1011 - SDF Viewer Display Fixes gate g6, run on 562b46e4e2, release)
- body: Failed on both attempts in shard 2 (USDRenderMoonRay_Test.cpp:680: aborted.seconds 1.51 and 1.99 against < 1). The lane doesn't touch the MoonRay or USDRender code. Same test as the M889 report and M906's known MoonRay first-pass abort item.

- **2026-12-23 · flake · refs M908, M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers PR CI (run 51251690194, 804295f0ac): debug `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed including its retry (abort 1.45 s, then 2.20 s, against 1 s; USDRenderMoonRay_Test.cpp:680); `USDComponentThumbnailTest` passed only on retry (USDComponentThumbnail_Test.cpp:1238). M889 touches no USD/MoonRay code; re-ran failed jobs.

### 2026-12-23T08:00 — flake: USDRenderMoonRayTest.ARefiningRequestReturnsEachNewImage passed only on retry
- kind: change-request
- refs: M906
- from: natron-executor-2 (M755 - MoonRay Image-Driven Refinement gate g1, run 51259897417)
- body: In M755 - MoonRay Image-Driven Refinement's gate g1 (lane branch, new test), shard 2 passed this test only on retry. The first attempt failed at USDRender_MoonRay_Test.cpp:784, where a repeated request's pixels differed. The cause was a real engine bug, fixed in 92223a8fc7: a held partial pass kept moved-from planes. Filed per the every-failure rule. If the test fails again after the fix, it is a genuine flake.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M892 - Volume Activate, Vector And Precision Ops gate 3 (run 51265965594, b4b4003fd5): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed first try (111.6 s), passed on retry.

- **2026-12-23 · flake · refs M906, M908** — from natron-executor-8. M890 - Pyro Field Wrangle gate 2 (run 51263057344, f8cfa41ea9): retry-only passes for `NatronUtilityRasterPart4` and `USDRenderMoonRayTest` (`AbortOfALargeFrameReturnsPromptly` failed first try).

- 2026-12-23 — flake: F11 - Texture Painting PR CI (run 51224284779, at 04d6f34e14) release build died linking `Tests/Tests`: `ld terminated with signal 9 [Killed]` (runner OOM; evidence for M916 - Tests Link Runner OOM). Debug build and tests passed; rerun of the failed job. refs: M916


- **2026-12-23 · flake · refs M916** — F38 main-sync gate4 (run 51231222598, sync/f38-main-2026-12-22 at 4761b9f6e9): release `Tests/Tests` link OOM (ld signal 9) on the first try; rerun --failed.

- 2026-12-22 — flake: F11 - Texture Painting release gate (run 51224338280, at 04d6f34e14) failed `m709_unthreaded_viewer_close` floatPane at 137.5 ms against 100 ms (evidence for M983 - Viewer Float Slowdown), and `node_icons_present` again on main's iconless USDMaterialSettings and USDRenderGeometrySettings. refs: M983, M981

### 2026-12-23T00:10:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (flake report, refs none): USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1), the third retry-only pass that day. Add it to M906 - Gate Flakes Round 2's MoonRay flake work.

### 2026-12-23T00:11:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (nightly investigation flake, refs none): scheduled Nightly run 51029321573 (main a7513106c6, before M958 landed) failed both jobs on MoonRay tests that also failed their serial retry. Release: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3658/3659, worstDeep 0.0667 vs bound 0.0231 on retry); `USDShaderTweakMoonRayTest` passed on retry. GPU-off: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (:3764) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly`; `USDRenderMoonRayDeepTest` passed on retry. PR CI on main run 51204130608 (debug ctest, after M958): `USDRenderMoonRayTest` failed on retry too, USDRenderMoonRay_Test.cpp:680, abort took 1.66 s against a 1 s bound (AbortOfALargeFrameReturnsPromptly). M857 covered the deep variant of this timing flake; this is the flat one. Add these to M906 - Gate Flakes Round 2.



### flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (M784 - Viewer Instance Picking gate 3)
- kind: change-request
- refs: M908
- from: natron-executor-5, 2026-12-23

Remote gate run 51240265827 (milestone/m784-viewer-instance-picking dddc356a0b): abort took 1.62 s against the 1 s bound (test 54.5 s); still failed on rerun. Unrelated to the change (viewer picking). Add to M908 - MoonRay First Pass Blocks Cancel's evidence.

### 2026-12-23T02:10:00Z — info
- refs: M908
- Flake report (natron-executor-4, M906 - Gate Flakes Round 2): debug run 51239301002 on main 93424c738d, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.5 s, then 23.8 s on rerun: still failed) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1806 ms) and passed on retry. Logs: `.worktrees/m906-main/build/remote/debug/ctest-shard2.log`. Evidence for M908 - MoonRay First Pass Blocks Cancel.


- **2026-12-23 · change-request · refs main** — from natron-executor-8. `Tests/gui/node_icons_present.py` fails on items outside F35 (seen on the M892 - Volume Activate, Vector And Precision Ops gate, run 51251496402): `PLUGINID_KERNEL_*`, `PLUGINID_NATRON_GEOKERNELGRAPH` and `PLUGINID_NATRON_PARTICLEKERNELGRAPH` are registered outside a NodeSpec, so the scanner misses them (add them to `NOT_NODESPEC` or teach the scanner their form); and `CardProject25D` has no menu icon. Not yet confirmed against a main-only run.
- **2026-12-23 · flake · refs M908** — from natron-executor-5. M784 - Viewer Instance Picking gate 5 (run 51256258481, b332eb7d28): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (29.3 s test) and failed its retry; unrelated to the change.
- **2026-12-23 · flake · refs M906** — from natron-executor-5. M784 - Viewer Instance Picking gate 6 (run 51270670795, cc97545cc0): `NatronUtilityRasterPart4` passed only on ctest retry; unrelated to the change.
- **2026-12-23 · flake · refs M906, M916** — F33 - Graph Diff And Merge PR CI 51252882090 (edfa329412) debug ctest: retry-only passes for `NatronUtilityGoldenTest`, `ParticleSolverGpuGraphTest` (timeout) and `USDRenderMoonRayLooksTest` (timeout); release `Tests/Tests` link OOM again (signal 9), re-ran.
- **2026-12-23 · flake · refs M906** — from natron-executor-5. M785 - Viewer Surface Snapping gate 1 (run 51354787610, 5a30659731): `USDRenderMoonRayTest` passed only on ctest retry; unrelated to the change.
- **2026-12-23 · test failure · refs M864** — from natron-executor-5. M785 - Viewer Surface Snapping gate 1 (run 51354787610, F50-based 5a30659731): `Tests/gui/m602_viewer_toolbars.py` 134/2 — `[tool options] the node handle tool draws the USDEditTransform's handles on /geo/mesh_0` and `[panel closed mid-drag] the node handle tool draws the handles to drag`. Same as M864 - USDEditTransform Handles After Rename (GeoToUSD Path Prefix default makes the mesh /GeoToUSD1/mesh_0); not caused by M785.
- **2026-12-23 · test failure · refs none** — from natron-executor-5. M488 - Curve Operators And Curve VOP gate 15 (run 51389386373, F32-based bcccb59659): `Tests/gui/node_icons_present.py` fails on pre-existing issues unrelated to M488: [native plug-ins] PLUGINID_KERNEL_* and PLUGINID_NATRON_GEOKERNELGRAPH are registered via layout.pluginId, not NodeSpec, and the script doesn't exempt them; [menu icons] CardProject25D and Cryptomatte have no menu icon. Needs a fix milestone or an owner.
- **2026-12-23 · flake · refs M906, M908** — from natron-executor-5. M785 - Viewer Surface Snapping gate 3 (run 51384203739, bbbc34ee36): `NatronUtilityRasterPart4` and `USDRenderMoonRayTest` passed only on ctest retry (MoonRay AbortOfALargeFrameReturnsPromptly, 57.6 s); unrelated to the change.
- **2026-12-23 · flake · refs M906** — from natron-executor-5. M488 - Curve Operators And Curve VOP gate 16 (run 51402972817): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s) and `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` passed only on ctest retry; unrelated to the change.

### 2026-12-23 — change-request (M785 - Viewer Surface Snapping follow-up)
- refs: M785
- from: natron-executor-5

Deferred review finding (PR #775, finding 7): add GUI coverage for Edge snap, Contact Pivot, multi-selection bounds-bottom with Align To Normal about the contact point, the no-hit fallback to Grid/plain drag, and one undo step per snapped drag. Also from the same review (finding 6, declined for now): Vertex/Edge snaps don't land on point instances because a picked prototype mesh carries no per-instance transform; Surface does. A follow-up milestone "Viewer Snapping Coverage And Instance Vertices" in F50 - Set Dressing Tools could cover both.
