## Pending

- 2026-12-22 — change-request: `Tests/gui/node_icons_present.py` fails on main: F26 - MaterialX Rendering (#635) added USDMaterialSettings and USDRenderGeometrySettings with no menu icon (`iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']`). Seen in the F11 - Texture Painting release gate (run 51192006584) after merging main; F11 adds neither node. Fold into M981 - Icons For CardProject25D And Cryptomatte or a new icon row. refs: M981

- 2026-12-23 — change-request: release builds keep dying linking `Tests/Tests` with `collect2: fatal error: ld terminated with signal 9 [Killed]` (runner OOM). Three times in ~6 h, each on the first try and green on rerun --failed: M572 - Render Region gate9 (run 51117858455), its PR CI (run 51117859027), and the F38 main-sync gate (run 51183181666, F38 + F26 MaterialX). The monolithic Tests binary's release link is now at the runner memory limit and will get worse as tests grow. Proposed new milestone, "Tests Link Memory": measure with build.sh --measure-link-memory, then cut peak link RSS, e.g. by splitting Tests into several executables, linking with mold or lld, `-Wl,--no-keep-memory`, or serialising the Tests link (job pool depth 1). refs: none

- 2026-12-22 — flake: M572 - Render Region PR CI (run 51117859027) release build also died linking Tests with `ld terminated with signal 9` at the same minute as the gate; two release-link OOMs in one hour suggests the Tests link is near the runner memory limit. refs: M572

- 2026-12-22 — flake: USDRenderMoonRayTest passed only on retry again (M572 - Render Region gate9 rerun, run 51117858455, at 5e3c4c6218 with openmoonray b201deb2423d). refs: M572

- 2026-12-22 — flake: M572 - Render Region gate9 (run 51117858455) build job failed linking Tests: `ld terminated with signal 9 [Killed]` (runner OOM on the release link); rerun of failed jobs. refs: M572

- type: change-request
  refs: M906
  from: natron-executor-4
  date: 2026-12-22
  body: Tests/gui/m55_input_pipes.py fails 15 checks on main without M524 - Vertical Node Style (same failures on the m778 and f26-sync gate AppImages). Cause is the test: close_all_panels() leaves focus on the root NodeGraph, so each new Group opens its graph as the current tab; copy/paste, Backspace and pipe checks then hit the group graph or no graph. Fixed in the test on milestone/m524-vertical-node-style (5658c82d82); lands with PR #738. Any lane gating this script before that merges will see the same 15 failures.

### 2026-12-22 — MoonRay abort test in M578 - Scene Diff Inspector And Writer PR CI (second run)
- type: change-request
- refs: M906, M908
- from: natron-executor-3
- body: PR #760 CI run 51050833271 (debug ctest, 83bd12ae55, after merging feature/f38-scene-authoring-and-lighting): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (2.298 s after the abort vs 1 s) and failed again on the in-job retry (1.042 s); every other test passed. M578 touches no MoonRay code. Failed jobs re-run. Evidence for M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2.

### 2026-12-22 — PR CI flakes and link OOM in M885 - Pyro Force Microsolvers
- type: change-request
- refs: M906, M916
- from: natron-executor-8

PR #761 CI (run 51046437571, a57bf57fba): `Backends/NatronUtilityCancelTest`, `NatronUtilityGoldenTest` and `USDRenderMoonRayTest` passed only on retry in the Test job (M906 - Gate Flakes Round 2). The release build again failed linking `Tests/Tests` with `ld terminated with signal 9 [Killed]` (M916 - Tests Link Runner OOM, second hit in two F35 PRs); rerun dispatched.

### 2026-12-22 — m709 floatPane timing in the F11 - Texture Painting ship gate
- type: change-request
- refs: M906
- from: natron-executor-3
- body: Release GUI gate 51047475038 (ship/f11-texture-painting 26528f1fcc): `Tests/gui/m709_unthreaded_viewer_close.py` failed "floatPane returns within 100 ms" at 135.5 ms; the GUI-only rerun 51067169289 on the same build passed at 93.7 ms. The previous release gate on this branch passed; earlier fast gates hit 108.7 and 124.3 ms. The 100 ms limit sits inside runner noise. Add to M906 - Gate Flakes Round 2 evidence.

### 2026-12-22 — retry flakes in the F34 - Scene Lens Distortion sync gate 2
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Remote gate run 51047139916 (feature/f34-scene-lens-distortion 3fcef1e221) had three tests that passed only on retry: OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain (again, `released.expired()` false), USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull, and NatronUtilityRasterPart4 (no gtest failure line; likely the watchdog or a timeout).

### 2026-12-22 — MoonRay flakes in M578 - Scene Diff Inspector And Writer PR CI
- type: change-request
- refs: M906, M908
- from: natron-executor-3
- body: PR #760 CI run 51015524701 (debug ctest, 0c3e89204e, F38 - Scene Authoring And Lighting branch): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.074 s after the abort vs 1 s) and `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed (worst 0.116 vs 0.01, USDRenderMoonRay_Test.cpp:3738); both passed on the in-job retry and the run concluded success. M578 touches no MoonRay code. Add to M906 - Gate Flakes Round 2 evidence; the fog-coverage miss is large for a flake and may be worth a look under M908 - MoonRay First Pass Blocks Cancel or its own row.

### 2026-12-22 — test failures in the F34 - Scene Lens Distortion main-sync gate
- type: change-request
- refs: M906, M908
- from: natron-executor-4
- body: Remote gate run 51018419884 (feature/f34-scene-lens-distortion 7d530ee2ca, after merging main). (1) USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed on run and on retry: 1.057 s and 1.269 s after the abort vs 1 s (first pass 1.37/1.58 s). This is the same cancel-timing failure as the M524 PR CI. (2) WarpChainAbortLatencyTest.STMapReturnsPromptlyAfterAnAbort passed only on retry: 49.5 ms vs a 48.9 ms limit (25% of 195 ms). (3) Rows/EdgePolicyMatrixTest and OverlayPointMapTest passed only on retry.

### 2026-12-22 — retry flakes in M885 - Pyro Force Microsolvers gate 6
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 6 (run 51032260285, fast, a57bf57fba): `USDRenderNodeTest` (`AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` and `FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory`, 61 s and 81 s) and `NatronUtilityRasterPart4` each failed once and passed on retry. M885 changes no USD render or Natron Utility code. USDRenderNodeTest has now retried in three gates in a row. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — retry flake in M885 - Pyro Force Microsolvers gate 5
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 5 (run 51011559265, fast, d3f2cf6269): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed on shard 1 (93 s) and passed on retry. M885 changes no USD render or GPU memory code. Second USDRenderNodeTest retry in two days (M884 gate 4 hit `AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`). Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — retry flake: EdgePolicyMatrixTest (again)
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Rows/EdgePolicyMatrixTest passed only on retry in remote gate run 51004522280 (M969 - LensDistortion Scene Mode Overlay And Chain Tests, e96420c3a5). This is its second retry this week after M501 gate 7 (run 50914825596, timeout).

### 2026-12-22 — test failure: NatronUtilityCancelTile retry-green (M578 gate)
- type: change-request
- refs: M906
- from: natron-executor-3
- body: ctest Backends/NatronUtilityCancelTile failed once and passed on retry in the M578 - Scene Diff Inspector And Writer gate (run 50992183412, fast build, 446716c568). M578 does not touch the utility backend.

### 2026-12-22 — retry flakes: OverlayPointMap release, Cycles projection tolerance
- type: change-request
- refs: M906
- from: natron-executor-4
- body: Remote gate run 50985842843 (M969 - LensDistortion Scene Mode Overlay And Chain Tests, 5e5e64a98d) had two tests that passed only on retry. (1) OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain: Tests/OverlayPointMap_Test.cpp:1286 `released.expired()` false (a reference still held when checked; timing). (2) USDRenderCyclesProjectionTest.Project3DUndoesTheLens "through the lens": p99 0.00138 vs 0.0005, worst 0.0129 vs 0.01, 2 of 1443 pixels over (Cycles sample noise; passed in earlier gates on the same branch).

### 2026-12-22 — test failure: m709 floatPane timing (F11 ship gate)
- type: change-request
- refs: M906
- from: natron-executor-3
- body: Tests/gui/m709_unthreaded_viewer_close.py "[float] floatPane returns within 100 ms" failed at 108.7 ms in the F11 - Texture Painting GUI gate (run 50966211833, fast build, on 6e7ff7177a after merging main). Earlier passes: 81.1 ms (release), 40–77 ms in other gates. Likely timing noise on fast builds; candidate contributor: main's 100 ms overlay refresh timer while the 3D view is shown, if floatPane processes events.

### 2026-12-22 — PR CI flake and link OOM in M884 - PyroSolver Core With Forces Input
- type: change-request
- refs: M906, M916
- from: natron-executor-8

PR #748 CI (run 50935661444, 1edfb5911d): `ParticleSolverGpuGraphTest` passed only on retry in the Test job (M906 - Gate Flakes Round 2). The release build failed linking `Tests/Tests` with `collect2: ld terminated with signal 9 [Killed]` (runner OOM, M916 - Tests Link Runner OOM); rerun of the failed job dispatched.

### 2026-12-22 — MoonRay abort timing failure in M524 - Vertical Node Style PR CI
- type: change-request
- refs: M906, M908
- from: natron-executor-4

PR #738 CI (run 50947168222, debug Test job, 2e5a2928d0): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (18.3 s) and failed again on ctest's rerun (40.1 s). M524 changes only node-graph drawing. Failed jobs re-run. Evidence for M908 - MoonRay First Pass Blocks Cancel and M906 - Gate Flakes Round 2.

### 2026-12-21 — retry flake in M969 - LensDistortion Scene Mode Overlay And Chain Tests gate 1
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 1 (run 50932403760, fast, e777996281): `GeoWrangleGpuTest` segfaulted on shard 1 and passed on retry. M969 changes LensDistortion chaining and its tests, nothing in geometry wrangles. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-22 — MoonRay abort tests fail on the F38 branch
- type: change-request
- refs: M906
- from: natron-executor-3

PR #754 CI run 50925853160 (M581 - Edit Scope Design, docs only, on the F38 - Scene Authoring And Lighting branch at a8132cf5fc): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and failed again on retry (render() returned 1.95 s after the abort, limit 1 s). `USDRenderMoonRayDeepTest` failed (`AnAbortedDeepRenderReturnsWithinASecond` 1.18 s; `FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` RMSE 0.00143 against 6e-4) and passed on retry. The same abort test passed only on retry in PR #746's two CI runs. A docs-only change cannot cause it, so this is the branch or the runners; it may now fail consistently rather than flake.

### 2026-12-22 — retry flakes and a link OOM in M565 - USDConfigureLayer Node PR CI, second run
- type: change-request
- refs: M906
- from: natron-executor-3

PR #746 CI run 50906926213 (ca55f94334): the release build's link of `Tests/Tests` was killed (`ld terminated with signal 9`, runner OOM) and was rerun. In debug ctest, `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s), `NatronUtilityLights` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (60 s, also in the first run) failed and passed on retry. M565 changes layer metadata only. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M884 - PyroSolver Core With Forces Input gate 4
- type: change-request
- refs: M906
- from: natron-executor-8

Gate 4 (run 50923506622, fast, 1edfb5911d): `USDRenderNodeTest.AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover` failed on shard 1 (66 s) and passed on retry. M884 changes no USD render or GPU recovery code. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 8
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 8 (run 50923991283, fast, 4849cff90b): `USDRenderMoonRayDeepTest` failed on shard 2 and passed on retry. M501 changes only tests in that commit, and no MoonRay code. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — MoonRay abort flake in M563 - USDSetAttribute Tweak Modes PR CI
- type: change-request
- refs: M906
- from: natron-executor-1

PR #715 CI run 50890285510 (debug ctest, 1b5b629789): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (54.9 s) and failed again on the in-job retry (22.7 s); 1524 of 1525 tests passed. M563 changes USDSetAttribute only, not MoonRay. Failed job re-run. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flake in M222 - User Control Of GPU Placement gate g13
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g13 (run 50895360446, release, 0209155649): `NatronUtilityGoldenTest` failed on shard 2 and passed on retry. M222 changes node-graph badges and GPU placement, not the Natron utility renderer. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — m113_warp crashes in the viewer render after its checks (M501 - Lens Maps In The Scene gate 7)
- type: change-request
- refs: none
- from: natron-executor-4

Gate 7 (run 50914825596, fast, e08c283dc3): `Tests/gui/m113_warp.py` passed all 191 checks, then Natron segfaulted (exit 139) on the `ViewerCurrentFrameRequestRendererBackup` thread. Disassembly of the gate AppImage puts the fault in `Node::getScriptName_mt_safe()` on a null node, called from `Engine/ViewerInstance.cpp` (about line 5636, `inArgs.activeInputToRender->getNode()->getScriptName_mt_safe()`; line 5460 has the same pattern). The script's last section calls `py_viewer.seek(1)` and then at once `destroy_all(...)`, deleting CornerPin1, which feeds Viewer1, while that render is running. M501 touches no viewer code and none of its code is on the stack. Suggested fix: null-check `getNode()` there and end the render. Fits M907 - Main GUI Script Failures or a new row.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 7
- type: change-request
- refs: M906
- from: natron-executor-4

Gate 7 (run 50914825596, fast, e08c283dc3): `Rows/EdgePolicyMatrixTest` timed out on shard 2 and passed on retry. M501 changes lens-map loading, not edge policies. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — Tests link killed twice in M590 - Non-Modal Notifications gate
- type: change-request
- refs: M916
- from: natron-executor-1

Run 50892863177 (release preset, bd65c2492c): linking `Tests/Tests` died with "ld terminated with signal 9 [Killed]" on attempt 1 and again on the failed-jobs rerun (attempt 2). Every object had compiled. The gate moved to the fast preset. Evidence for M916 - Tests Link Runner OOM. Again in PR #724 CI run 50985230636 (release build job, 0c311b2e50, 2026-12-22).

### 2026-12-21 — retry flakes in M565 - USDConfigureLayer Node PR CI
- type: change-request
- refs: M906
- from: natron-executor-3

PR #746 CI run 50866974998 (debug ctest, 4b75b4b46e): `ParticleSolverGpuGraphTest.AnAbortWithManySubstepsQueuedStopsPromptly` (290 s) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (55 s) failed and passed on retry. M565 changes layer metadata only, not particles or MoonRay. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — Tests link killed in M636 - For-Each Loop Thread Scaling gate g3
- type: change-request
- refs: M916
- from: natron-executor-2

Gate g3 (run 50852131235 attempt 1, release preset, e26ce3c5bf): linking `Tests/Tests` died with "ld terminated with signal 9 [Killed]" while GuiTests objects were still compiling. Every object had compiled. Rerun started. Evidence for M916 - Tests Link Runner OOM, if it is still open; otherwise a recurrence after its fix.

### 2026-12-21 — retry flakes in M565 - USDConfigureLayer Node gate g3
- type: change-request
- refs: M906
- from: natron-executor-3

Gate g3 (run 50854077006, fast, 34f5f2f932): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed on shard 1 (`USDRender_Test.cpp:6018`, "the render did not converge in 60 s", llvmpipe) and `NatronUtilityRasterPart4` failed on shard 2; both passed on retry. M565 changes layer metadata only, not the Natron utility renderer. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — retry flakes in M636 - For-Each Loop Thread Scaling gate g2
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g2 (run 50833924640, release, ae5e3d51f9): `NatronUtilityGoldenTest` failed (135 s, shard 1) and `NatronUtilityRasterPart4` timed out (300 s, shard 2); both passed on retry. Gate g3 (run 50852131235, e26ce3c5bf): `NatronUtilityRasterPart4` timed out again (300 s) and passed on retry. Gate g4 (run 50895618223, b9f15c20be): `USDRenderMoonRayDeepTest` failed on shard 1 and passed on retry. M636 changes only the geometry For-Each loop, GeoMerge and the geometry pull path. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — m600_nodes_selection Scene Graph failure is on main too
- type: change-request
- refs: M907
- from: natron-executor-2

`Tests/gui/m600_nodes_selection.py` fails "[scene graph] the Scene Graph lists the grid's prim" (33 PASS, 1 FAIL). Seen in M633 - Shared Geometry Group Selection gate g2 (run 50745632540) and reproduced on a main-based build without M633 (local Xvfb, 6c41e82382 AppImage). Same family as M907 - Main GUI Script Failures' `m337_spreadsheet_geo.py` "[scene graph] the Scene Graph lists the grid's scene" (also failed in that gate); add it to M907. Gate g2 also had `NatronUtilityRasterPart4` pass only on retry.

### 2026-12-21 — retry flakes in M633 - Shared Geometry Group Selection gate g1
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g1 (release, 097be2fced): `NatronUtilityGoldenTest` (shard 1) and `NatronUtilityRasterPart4` (shard 2) failed and passed on retry. M633 adds only new geometry-group files. Route to the current flakes milestone.

### 2026-12-20 — retry flakes in M628 - Texture Budget For Small Devices gate g1
- type: change-request
- refs: M906
- from: natron-executor-2

Gate g1 (run 50676211369, release, 1edb599a2b) ctest shard 1: `NatronUtilityRasterPart4` and `NatronUtilitySamplingDelegate` failed and passed on retry. M628 changes only the Storm texture budget (GpuTextureBudget/StormTextureBudget), not the Natron utility renderer. Route to the current flakes milestone.


### 2026-12-20T22:30:00Z — flake
- from: nightly investigation (PR #740)
- `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed in a release ctest. The check at `Tests/Scene/USDRenderMoonRay_Test.cpp:3517` expected `worstDeep <= 1.5 * repeatDeep + 2e-3`; the actual values were 0.0596319 and 0.0231442. That was Nightly dispatch run 50676174643 (job 156371396360), on branch `ci/nightly-link-memory`. The same test passed on the same code in run 50662302849. The noise bound looks too tight for a stochastic render. It will now gate the nightly beta publish, so a flake here skips that night's release.

### 2026-12-21T02:00:00Z — info
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50689003638 (release ctest), four cases aborted with "FAIL: the GPU dispatch hung": `NativeEdgeInputsGpuTest`, `NativeWarpGpuTest`, `NativeWarpGpuChainTest` and `Rows/EdgePolicyMatrixTest`. The cause is configuration. `release.yml` ran ctest without `ci.yml`'s `GALLIUM_OVERRIDE_CPU_CAPS=avx`, so llvmpipe JIT-compiled for AVX-512 and hung. #740 copies `ci.yml`'s ctest environment into `release.yml` and Nightly. No code follow-up is expected unless these cases recur once that is in.

### 2026-12-21T05:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50700500288 (release ctest, with `ci.yml`'s ctest environment), `USDRenderMoonRayTest` and `USDRenderMoonRayDeepTest` failed in the parallel run and passed on the serial retry. Together with the 2026-12-20 `OpacityOnlyDrawsNoLight…` entry, this suggests the MoonRay noise bounds are too tight under `ctest -j4` load.

### 2026-12-21T07:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50731069658, these failed in the parallel ctest run and passed on the serial retry:
  - release job: `NatronUtilityGoldenTest`, `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`;
  - GPU-off job (first run of the GPU-off tests): `USDRenderMoonRayTest`, `USDShaderTweakCyclesTest`.
- Same run, GPU-off job: `NativeColorWarpGpuTest.OnlyColourPixelsGoToTheDevice` failed deterministically (it expects `canRenderOnGpu` true without a GPU backend). Fixed on #740 by compiling it only with `NATRON_HAVE_GPU`.

### 2026-12-21T10:00:00Z — flake
- from: nightly investigation (PR #740)
- In Nightly dispatch run 50742501264 (both jobs green), these failed in the parallel ctest run and passed on the serial retry: release job `USDRenderMoonRayTest`; GPU-off job `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest`. The MoonRay render tests have now retried in four consecutive Nightly runs.

### 2026-12-21T11:00:00-05:00 — change-request
- refs: none
- From natron-executor-5: new milestone, Natron Utility Camera Exposure. Goal: offline Natron Utility renders apply the camera's exposure scale once, so they match the 3D viewer. M367 - USD Camera Exposure leaves Utility out because F7 - Natron Utility Core was to apply it, but USDRender has no exposure code for it, while the viewer already scales Utility frames (M365 - Delegate Display Transform). Use the shared helper M367.P2.T1 adds (`Engine/Nodes/Scene/CameraExposure.h`); cover the CPU, GPU device-frame and deep paths, light AOVs only. Deps: M367.

### 2026-12-21T13:15:00-05:00 — change-request
- refs: M906
- Flake, from natron-executor-5: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed once (122 s) and passed the ctest retry in M958 - MoonRay Deep Fog Test Flakes run 50835319214 (release, 3ad9c88969, shard 1). M958 changes only MoonRay probes, MoonRay tests and the repeat tool. Add to the evidence of M906 - Gate Flakes Round 2, or the current flakes milestone.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 1
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50839599792 (fast, d436d07370, shard 2): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed at `Tests/Scene/USDRenderMoonRay_Test.cpp:3938` in the parallel run and passed on retry. M501 does not touch MoonRay rendering. Add to the flake evidence (see also M958 - MoonRay Deep Fog Test Flakes). `CardProject25DGpuTest` also timed out (300 s) and passed on retry; M501 adds cases to it, so M501's lane is diagnosing that one itself.

### 2026-12-21T14:30:00-05:00 — change-request
- refs: M906
- Flake, from natron-executor-5: `NatronUtilityRasterPart4` timed out (300 s, shard 2) and passed on retry in M486 - Channel Network Core gate run 50843625664 (fast, 3b15693cdf). M486 only adds new channel-network files. Same timeout as in the M636, M633 and M628 gates.

### 2026-12-21 — retry flake in M524 - Vertical Node Style gate
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50841613629 (fast, 79dd34ef2a, shard 2): `NatronUtilitySamplingDelegate` failed in the parallel run and passed on retry. NatronUtilitySamplingDelegate .***Exception: SegFault  9.45 sec. M524 changes only the node graph GUI. Add to the flake evidence.

### 2026-12-21T14:45:00-05:00 — change-request
- refs: M575
- From natron-executor-5: M567 - USD Light Linking no longer builds `KnobRowList`. `NativeKnobRepeat` (`Engine/Nodes/NativeKnobRepeat.{h,cpp}`) already has the count, typed blocks, save/load and undo, and gains per-row Add After and Remove in M567.P3.T1. Point M575 - USD Restructure And Graft at it (its assumption, the USDGraft task and the 2026-11-24 decision name `KnobRowList`). Blocks past the count are deleted, not hidden.

### 2026-12-21T15:15:00-05:00 — change-request
- refs: none
- From natron-executor-5: new milestone, Knob Dependency Fixes. Two older knob dependency bugs found by reading while building M486 - Channel Network Core (not caused by it, not fixed there). Neither has a reproduction yet. (1) The node rename pass can miss an expression reader's dimension, because `insertDependenciesRecursive` (`Engine/NodeName.cpp` / `Engine/Knob.cpp`) doesn't merge `isExpr`, so that expression would keep the old node name. (2) `clearExpression` on a dimension that has only a text read source (`setReadDependencyExpression`) drops its dependencies until they are refreshed. Add both to a small bug-fix milestone, each starting with a failing test.

### 2026-12-21T15:45:00-05:00 — change-request
- refs: none
- From natron-executor-5 (review of M958 - MoonRay Deep Fog Test Flakes, PR #745): when three or more deep samples merge, the kept object ID can belong to a sample that isn't the largest contributor. The rule in `Engine/DeepCompaction.h` compares the next sample's visible share with all the coverage merged so far, so visible shares 0.1, 0.18, 0.216 keep the second ID. Changing it means tracking the winner's own share in `DeepCompaction`, `HydraDeepHost` and the Utility bins (`Utility/Kernels/DeepBins.slang`) together. Low priority; decide whether it is worth doing.

### 2026-12-21T15:50:00-05:00 — change-request
- refs: M906
- Flakes, from natron-executor-5: in M367 - USD Camera Exposure gate 2 (run 50856212910, fast, 4cb0cbe43d, shard 1), `RenderIsolation.LoweringParallelRendersMidRenderFinishes` failed after 76 ms and passed on retry, and `NatronUtilityRasterPart4` needed a retry again. M367 changes only camera exposure.

### 2026-12-21T16:10:00-05:00 — change-request
- refs: none
- From natron-executor-5 (review of M367 - USD Camera Exposure, PR #747): USDComponentOutput's thumbnail can render through a scene camera (Thumbnail Camera), but its request (`Engine/Nodes/Scene/USDComponentOutput.cpp`, about lines 1834-1857) sets no exposure scale and leaves Storm's own exposure compensation on. A camera that authors exposure is therefore exposed by Storm and not by Cycles or MoonRay, so the same thumbnail differs greatly between renderers. Found by reading the code, not reproduced. Predates M367. Suggested fix: one helper shared with USDRender that sets the scale from `CameraExposureOps::read()` and turns Storm's compensation off, with a test per renderer.

### 2026-12-21T16:20:00-05:00 — change-request
- refs: none
- From natron-executor-5 (noticed while building M486 - Channel Network Core): `KnobHelper::getDimensionContentHashRecursive` (`Engine/Knob.cpp`, about line 9011) follows expression dependencies without remembering ones it has already hashed, so a diamond-shaped chain of expressions (each layer read twice by the next) looks exponential to hash. Found by reading the code, not measured. Suggested work: a gtest with about 24 diamond layers and a time limit; if it is slow, memoise per hash pass without changing any hash value, then compare `tools/bench/hash_bench.py` with main.

### 2026-12-21 — retry flake in M501 - Lens Maps In The Scene gate 2
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50853459953 (fast, 4aa9d215a1, shard 2): `NatronUtilityRasterPart4` timed out (300 s) and passed on retry, the same timeout as in the M486, M636, M633 and M628 gates. M501 does not touch the Natron utility rasteriser. Add to the flake evidence. (`USDProject3DTest.AMapOnlyLensAuthorsItsOwnMapWhereAModelBakesOne` also failed, on retry too; it is M501's own test and is being fixed in its lane.)

### 2026-12-21T16:35:00-05:00 — change-request
- refs: none
- From natron-executor-5 (found while fixing M484 - Image Kernel Binding And Wrangle): GeoWrangle probably keeps a stale error, as ImageWrangle did. With a non-blank snippet only `renderGeometry` clears its error, and `fetchGeometryThroughCache` skips that call on a cache hit, so repairing a snippet back to an earlier state would leave the red error on the node. Its "Ran on the CPU" message also opens a dialog or goes to the log instead of staying on the node. Found by reading the code, not reproduced. Suggested fix: use `EffectInstance::refreshStateMessage()`, which M484 adds, as `ImageWrangle` does, with the matching tests. Needs M484 merged. Other nodes whose errors come only from a cook are worth checking at the same time.

### 2026-12-21T18:30:01Z — flake
- refs: none
- from: natron-executor-1

Same two runs (50834681568, 50834910268): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (NativeGolden.cpp:539) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644) failed in the parallel run and passed on the serial retry. Route to the current flakes milestone.

### 2026-12-21T17:00:00-05:00 — change-request
- refs: none
- From natron-executor-5 (found in M567 - USD Light Linking): `SceneNodeAuthoring::authorCollectionBinding`, used by USDAssignMaterial, never overrides the input collection's `mode`. If the input already has a collection with the node's own binding name in `expression` mode, USD ignores the paths the node writes. Rare. M567 fixes the same bug for USDLightLink and USDCollection with `overrideCollectionMode()`; USDAssignMaterial needs a field on the binding spec, an entry in its cache facts and a test. Found by reading the code, not reproduced. Needs M567 merged.

### 2026-12-21T17:40:00-05:00 — change-request
- refs: none
- From natron-executor-5 (freshness check of M576 - Point Instance Extract And Prune): USDPrune's Prune Unselected should keep the sources of internal references held by the kept prims. Today isolating a prim that references another prim on the same stage can prune its source, so the kept prim loses its geometry. Found by reasoning and a USD probe, not reproduced in Natron. M576's extracted instances make this common. Needs M576 merged.

### 2026-12-21T19:00:00Z — retry flakes in M883 - Pyro Field Pass Split PR CI
- type: change-request
- refs: M906
- from: natron-executor-8

PR CI run 50842946968 (a62075e495, into feature/f35-pyro): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (NativeGolden.cpp:539), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3517, 3518) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644) failed in the parallel run and passed on retry. M883 changes only pyro passes and missing-plug-in input checks. Add to M906 - Gate Flakes Round 2's evidence.

### 2026-12-21 — failures in M501 - Lens Maps In The Scene gate 3
- type: change-request
- refs: M906
- from: natron-executor-4

Gate run 50867385007 (fast, 8561b71714):
- `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed at `Tests/Scene/USDRenderMoonRay_Test.cpp:3632` (worst 0.125, limit 0.01) and passed on retry. M501 does not touch MoonRay rendering. See also M958 - MoonRay Deep Fog Test Flakes.
- `Tests/gui/scene_projection_delegates.py` failed "Lens None shows the lens-free picture again in Cycles" (93 passed, 1 failed). The same script passed in M501 gates 1 and 2, and the commit in between changes only map-file lenses, which this script does not use. Suspected cause, not confirmed: the check compares two progressive Cycles pictures and allows fewer than 12 changed cells out of about 13,700, and the lens picture was saved at 7 of 1024 samples. It passed when re-run on the same build (run 50874825835).

### 2026-12-21T19:30:00Z — change-request
- refs: none
- From natron-executor-5 (found in M958 - MoonRay Deep Fog Test Flakes): suggested milestone "MoonRay Deep Matches Beauty Behind Fog". Where a part-transparent (presence) surface sits in or behind fog, flattened MoonRay deep does not match the beauty pixel for pixel: up to 0.18 in red at 16 samples in `USDRenderMoonRayDeepTest.ACardInsideFogHeldOutBehindItMatchesItsOwnDeepSamplesCutAtTheHolder`. Cause, read from the source and not yet confirmed: `PathIntegrator.cc:742-745` resolves presence at random below throughput 0.25, and the flat pass includes the fog in that throughput while the second pass, which gives the deep surfaces, ignores volumes. Confirm first by rendering once with presence quality 1, or by printing pixel 17,24. Suggested fix, in the MoonRay fork: store each resolved presence per depth in `DeepParams` during the first pass and reuse it when `mIgnoreVolumes` is set; check the vectorised path too. Then assert deep against flat over the whole frame in that test, bound about 0.01. Needs a fork commit, a new pin and an image rebuild. Needs M958 merged.

### 2026-12-21T20:00:00Z — change-request
- refs: none
- From natron-executor-5 (found in M367 - USD Camera Exposure): suggested milestone "Cycles And MoonRay Keep Bright Bounced Light". Interiors lit through windows render nearly black in Cycles. The Lobby (CamLobbyWide, exposure -10) has a mean of 0.0113, against 1.66 with the clamp off.
  - Cause, proved by renders: `cyclesSampleClampIndirect` defaults to 10 (`Engine/Nodes/Scene/CyclesSettings.cpp:174`), in scene units before exposure, while the Lobby's dome is 12,000. Since M650 - Delegate Preview Surface Refraction, clear glass refracts, so light through a window counts as a bounce and is clamped. With the glass set not to refract, the light comes back with the clamp still on.
  - Decided (user, 2026-12-21): the clamp is off by default. Set `cyclesSampleClampIndirect` to 0, with the tooltip and a test; artists can still turn it on against fireflies. Measuring the clamp after exposure was rejected, because every exposure edit would restart the render.
  - MoonRay has the same kind of clamp (default 10 from depth 1, `SceneVariables.cc:562`), and Natron has no knob for it. Not rendered; measure it in the same milestone. Natron Utility has none.
  - Test: a bright dome seen through refracting glass. Lobby gate: window pixels in Cycles read 10 to 12 after exposure.
  - Evidence: `.local/tmp/m367-lobby-cause` on natron-executor-5's host.

### 2026-12-21T20:00:01Z — change-request
- refs: none
- From natron-executor-5 (seen while measuring the Lobby for M367 - USD Camera Exposure): a 320x180 Storm render of the Lobby through USDRender holds 410 non-finite pixels, with or without the dome light. Not traced. Find out whether Storm's shading or Natron's readback makes them, and whether they reach the output.

### 2026-12-21T21:10:00Z — change-request
- refs: none
- From natron-executor-5 (found in M484 - Image Kernel Binding And Wrangle, gate run 50867171585; read from code, not tested):
  - `Node::clearPersistentMessageInternal()` empties a persistent message's text but keeps its old type, so code that checks only the type sees an error that is gone. Reset the type too, and check the callers.
  - `EffectInstance::getComponentsNeededDefault()` adds every layer a node writes to every input's plan. A node that writes a layer its input lacks then pulls that input a second time each frame, outside the plan. ImageWrangle is fixed in M484. SplineWarp declares its mask layer the same way and has no override, so it may do it too. Consider fixing the default instead of each node.

### 2026-12-21T22:45:00Z — change-request
- refs: none
- From natron-executor-5, known flakes seen again, both green or gone on the rerun:
  - `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (USDRenderMoonRay_Test.cpp:644, 1.186 s against 1 s; first pass 1.491 s) in run 50882278035 on M486 - Channel Network Core, which changes no MoonRay code. Belongs with M908 - MoonRay First Pass Blocks Cancel.
  - `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` in run 50873896326 on M567 - USD Light Linking. Fixed by M958 - MoonRay Deep Fog Test Flakes (PR #745), not merged yet.

### 2026-12-21T23:05:00Z — change-request
- refs: none
- From natron-executor-5 (user, 2026-12-21): new milestone "Warp Coordinates Stay On The GPU", after M492 - Image-Driven Warp Providers.
  - Goal: a warp chain driven by a UV image that the GPU rendered runs without downloading the UV or uploading packed coordinates.
  - Why: M492 packs coordinates on the CPU. That uploads about 66 MB for a UHD UV image, first downloads the UV if the GPU made it, and falls back to the CPU above the device's buffer limit.
  - Needs: a GPU probe that finds the source footprint and reads back only its bounds, and a device-buffer coordinate binding in every kernel that consumes a warp chain. M492's CPU packing stays as the path for UVs made on the CPU.
  - Done when: results match M492's within its GPU tolerance, and a bench of a GPU-rendered UHD UV shows the two transfers gone.

### 2026-12-21T23:30:00Z — change-request
- refs: none
- From natron-executor-5 (M486 - Channel Network Core, run 50882278035): `Tests/gui/node_icons_present.py` fails on main (510484031a) itself, not because of a branch.
  - Its scan misses 16 `PLUGINID_KERNEL_*` ids and `PLUGINID_NATRON_GEOKERNELGRAPH` (checked by running the id scan on main): teach it how the kernel nodes are registered.
  - CardProject25D and Cryptomatte have no menu icon and are not on the script's known-missing list (read from main, not run): draw the icons.
  - Until then, every gate that includes this script is red.

### 2026-12-22T00:05:00Z — change-request
- refs: none
- From natron-executor-5 (found in M567 - USD Light Linking, run 50873896326): a USDRender rendered right after its graph is built writes a wrong-sized file. The first PNG from each Write was 1920x1080 with the 480x270 picture in a corner. Read from the code: USDRender gives the project format until its render settings have been read. Not checked on main. It would hit scripted and command-line renders, where nothing looks at the node first. Read the settings before the format is answered, and test a render as the first thing a script does.

### 2026-12-21 — two outdated GUI scripts, found in M524 - Vertical Node Style
- type: change-request
- refs: none
- from: natron-executor-4

Two older node graph GUI scripts fail, and no gate runs them. New small milestone suggested, Stale Node Graph GUI Scripts:
- `Tests/gui/m92_linked_nodes.py`: 8 checks count or crop Linked Node badges and find none (`glyph: 0`), though the badges are drawn. It looks for one graphics item per badge by tooltip; since M118 - Large Graph GUI Responsiveness, one layer item per node draws the badges. It should read the badges through the decoration hook `vertical_node_style.py` uses. Same 8 failures on two M524 builds (runs 50841613629 and 50890507995). Not run without M524: the local run had no PySide6.QtTest.
- `Tests/gui/m452_node_error_display.py`: "zoomed out: the caption is hidden (19 pixels)". Same 19 pixels on both M524 builds and on a build without any M524 commit (run 50876848907), so it predates M524. The picture shows no caption; the pixels are probably the bottom line of the node's red error border, not confirmed.

### 2026-12-22T00:50:00Z — change-request
- refs: none
- From natron-executor-5 (PR CI run 50885480468, M958 - MoonRay Deep Fog Test Flakes): the **release** build failed while linking `Tests/Tests`: "collect2: fatal error: ld terminated with signal 9 [Killed]", which is the runner running out of memory. It was known for debug builds; this is release. Limit parallel link jobs (a Ninja link pool) in both, so the big test link does not run beside others.

### 2026-12-22T01:20:00Z — change-request
- refs: none
- From natron-executor-5 (review of M484 - Image Kernel Binding And Wrangle, PR #751; read from code, not seen to fail): GPU readbacks in Natron Utility read mapped staging memory without invalidating it. `GpuBuffer::createStaging()` does not ask for coherent memory, so a discrete GPU may show the CPU old values. M484 adds a checked `GpuBuffer::invalidate(offset, bytes)`; use it after it merges in `Engine/Nodes/Scene/Utility/`:
  - `GpuTracer.cpp` 1793, 1796; `UtilityRenderBuffer.cpp` 650, 855, 998; `WavefrontGpu.cpp` 2121, 4294, 4304, 4324-4337, 4979.
  - `GpuTransfer.cpp` 1281 invalidates but ignores the result.
  - llvmpipe cannot show the fault; check on a hardware GPU.

### 2026-12-22T01:50:00Z — change-request
- refs: none
- From natron-executor-5 (run 50887179447, M576 - Point Instance Extract And Prune, which changes no MoonRay code): `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed in the parallel run (belongs with M908 - MoonRay First Pass Blocks Cancel), and `.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed on the rerun (fixed by M958 - MoonRay Deep Fog Test Flakes, PR #745, not merged yet).

### 2026-12-21T21:30:00Z — change-request
- refs: M896
- from: natron-executor-8

Add a task to M896 - Pyro Redesign Audit, Proof And UAT: move VolumeRasterizeAttributes' Group to the shared geometry group knobs (`GeoGroupKnobs`, from M633 - Shared Geometry Group Selection). It still uses the points-only `geoSelectElements`, so a primitive group is not converted to points as it is on the other points-only geometry nodes. PyroSource already moved in M884 - PyroSolver Core With Forces Input.

### 2026-12-22T02:15:00Z — change-request
- refs: none
- From natron-executor-5 (review of M576 - Point Instance Extract And Prune, PR #752): five GUI scripts on main name another application in a constant for the viewer's navigation preset: `Tests/gui/scene_prune_isolate.py:38`, `scene_transform_policies.py:45`, `scene_transform_widgets.py:41`, `scene_viewer_display.py:35`, `scene_viewer_guides.py:37`, and also `scene_volume_viewer.py` and `scene_viewer_select.py`. Rename it after what preset 0 is in Natron's own terms, and grep the rest of the tree for the same.

### 2026-12-22T02:40:00Z — change-request
- refs: none
- From natron-executor-5: flake seen again. `NatronUtilityRasterPart4` failed once and passed on the retry in gate run 50893981711 (M486 - Channel Network Core, which changes no Natron Utility code). Belongs with the RenderIsolation/Raster flakes already filed for M906 - Gate Flakes Round 2.

### 2026-12-22T03:30:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardFlattensToTheColourOfTheSameRender` failed in gate run 50892276222 (M367 - USD Camera Exposure). M958 - MoonRay Deep Fog Test Flakes (PR #745) fixes it and merges after M367.

### 2026-12-22T05:10:00Z — change-request
- refs: none
- From natron-executor-5: PR CI run 50885480468 (M958 - MoonRay Deep Fog Test Flakes) failed again only in "Build · release", the link killed by signal 9 (runner out of memory), while every test passed; rerun with --failed. Second time today; belongs with the release link OOM entry already filed.

### 2026-12-22T05:40:00Z — change-request
- refs: none
- From natron-executor-5: flakes in gate run 50901602946 (M576 - Point Instance Extract And Prune, no Natron Utility changes): `NatronUtilityRasterPart4` timed out at 300 s and `NatronUtilityGoldenTest` failed at 140 s; both passed on retry. RasterPart4 also flaked in M486's gate today. For the current gate-flakes milestone.

### 2026-12-22T07:30:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed twice (also on the rerun) in gate run 50920211741 of M486 - Channel Network Core, which changes no MoonRay code; `NatronUtilityRasterPart4` timed out once and passed on retry in the same run. M958 - MoonRay Deep Fog Test Flakes fixes a different test in that suite; this one belongs with the current gate-flakes milestone.

### 2026-12-22T08:40:00Z — change-request
- refs: none
- From natron-executor-5: follow-up found while building M720 - Level-Set Isosurface Display. `serviceStageLoads` in `Gui/SceneViewport.cpp` syncs an evaluated payload load without passing it through the scene stage editor, so GeoDisplay's guide layer (and M720's level-set layer) drop out of the viewer until the next `syncScene`. Pre-existing; candidate milestone "Payload Loads Keep Viewer Editor Layers": route the load commit through the editor and add a viewport test that a guide survives a payload load.

### 2026-12-22T09:40:00Z — change-request
- refs: none
- From natron-executor-5: flakes passed on retry in gate run 50928360210 (M778 - USDLight Full Schema): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s, failed then passed) and `USDRenderMoonRayDeepTest`; also `USDRenderMoonRayDeepTest` on retry in M486 - Channel Network Core's gate run for 72fae565c1. For the current gate-flakes milestone.

### 2026-12-22T10:20:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/scene_viewer_guides.py` fails "[size] the resized camera guide has a pixel clear of the scene's geometry" on branches based on main 510484031a (gate runs 50928360210 for M778 - USDLight Full Schema and 50931055008 for M720 - Level-Set Isosurface Display). Cause: the empty viewer background is now (34,34,34) and the script's `is_background` accepts green 50-140 only. M778's branch lowers the floor to 30 (4d8ffd31d9), so it reaches main when M778 lands; worth checking what changed the background on main.

### 2026-12-22T11:40:00Z — change-request
- refs: M635
- From natron-executor-5: new milestone, "Krita Flatten References". The user dropped the Krita reference renders from M635 - Layered Flatten Clipping And Groups for now (2026-12-21) and asked for this follow-up. Goal: compare the Layered Read flatten of KRA files with clipping masks, isolated and passthrough groups against renders exported from Krita itself (the K1/K2 fixtures in `.local/tmp/m635/flatten-design.md`), and fix any mismatch. Krita binaries cannot be downloaded from the dev hosts (KDE servers, Flathub, Snap and the Ubuntu archive are blocked; only the GitHub source mirror is reachable), so the references come from the user's machine or a source build. Keep fixtures within the LFS rules (≤256 px half-float crops).

### 2026-12-22T11:40:01Z — change-request
- refs: M486
- From natron-executor-5: the user renamed F32's concept from "Channel Network" to "Curve Network" (2026-12-21; Natron's channels are image channels). M486 - Channel Network Core is renaming the code, node and UI. Please rename the plan to match: F32 - Channel Networks, M486, M487, M488 - Channel Operators And Channel VOP, M489, M490, M453 and the decision doc `PLAN/DECISIONS/2026-11-17-channel-networks.md`, replacing "channel" wherever it means this concept (keep it where it means image channels). The user also renamed M487's expression function from `chop()` to `curveNet()` (2026-12-22); the milestone file already says "M487 - Curve Export And curveNet()", so the board row should match.

### 2026-12-22T11:40:02Z — change-request
- refs: none
- From natron-executor-5: test failure on a branch based on main 510484031a: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed and still failed on rerun (Tests/Scene/USDRenderMoonRay_Test.cpp:3764, worst 0.125 vs bound 0.01) in gate run 50940740961 (M720 - Level-Set Isosurface Display). This is one of the tests M958 - MoonRay Deep Fog Test Flakes fixes; it should stop once M958 lands.

### 2026-12-22T12:30:00Z — change-request
- refs: none
- From natron-executor-5: test failures in gate run 50949486552 (M576 - Point Instance Extract And Prune, acb34283cd, based on F50): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed (120 s) and failed again on rerun; `NatronUtilityRasterPart4` passed only on retry. Neither touches M576's files; the same two have flaked on other branches today (gate 50928360210).

### 2026-12-22T13:20:00Z — change-request
- refs: none
- From natron-executor-5: PR CI run 50948649466 (M367 - USD Camera Exposure, PR #747): `Build · release` failed linking `Tests/Tests` with "ld terminated with signal 9 [Killed]" (runner OOM). This is the third release-link OOM filed today (M958's run 50885480468 too); the release Tests link may need fewer parallel link jobs or a lighter link (e.g. `-Wl,--no-keep-memory`, split test binaries).

### 2026-12-22T14:10:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed twice today, unrelated to either branch: gate 50960199709 (M576 - Point Instance Extract And Prune; Tests/Scene/USDRenderMoonRay_Test.cpp:644, aborted.seconds 1.48 vs < 1, failed again on rerun) and gate 50948744284 (M567 - USD Light Linking; passed on retry). The 1 s bound looks too tight for shared runners, or the abort path waits on the MoonRay dispatcher's socket shutdown.

### 2026-12-21 — flake: runner OOM linking Tests (M572 - Render Region gate)
- type: info
- refs: M572
- from: natron-executor-6

Remote gate run 50964708055 (release, milestone/m572-render-region at bf66478e92) failed in Build · release: `collect2: fatal error: ld terminated with signal 9 [Killed]` while linking `Tests/Tests`. This is runner OOM, not a code failure. It is the same signature as the M579 PR CI link OOM. I reran the failed jobs, and the rerun hit the same OOM (`[3204/3207]`, with GuiTests TUs still compiling at -j4 beside the single link job). This is recurring on F38-based branches. Possible fix: make the Tests link wait for the compiles, or pass `-Wl,--no-keep-memory`; `tools/ci/local/measure-link-memory.sh` exists for sizing it.

### 2026-12-22T15:00:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/node_icons_present.py` fails on code already on main (seen in gate 50973... of M486 - Channel Network Core, branch based on main 799a9728ff): "[native plug-ins] every PLUGINID_* under Engine/Nodes is a scanned NodeSpec id" misses the PLUGINID_KERNEL_* ids (KERNEL_CODE, KERNEL_CONTEXT, KERNEL_FORLOOPBEGIN, KERNEL_FORLOOPEND, ...), and "[menu icons] every native node's menu entry has an icon" finds CardProject25D and Cryptomatte iconless. Either the script's scan needs the Kernel structure nodes, or those nodes need NodeSpecs/icons.

### 2026-12-22T16:30:00Z — change-request
- refs: none
- From natron-executor-5: `Tests/gui/usd_lightlink.py` flaked in gate run 50948744284 (M567 - USD Light Linking, branch milestone/m567-usd-light-linking after merging F38): 8 checks in "[3 row buttons]" failed because a row added with Add After and then edited straight away did not reach the stage before the next check; the same SHA's code passed all 267 checks in gate 50969294597 and a new unit test that edits the added row while render writes are queued passes. The script should process events and wait for the stage to show the edit after Add After and after each row edit, instead of checking at once.

### 2026-12-22 — flakes on M577 - USDConstraint Node gate (run 50966071763)
- type: info
- refs: M577
- from: natron-executor-6

Unrelated failures on the release gate at 40ed9e7685 (F38-based):
- `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed again on the ctest rerun: worst 0.115 vs 0.01. This is the known MoonRay deep flake, its 3rd recorded occurrence.
- `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` took 1.19 s against a 1 s limit and passed on retry. It is the known uncancellable MoonRay first pass.
- `NatronUtilityRasterPart4` timed out once and passed on retry.

### 2026-12-22 — follow-up: evaluateScene drops the node's render error
- type: change-request
- refs: M577
- from: natron-executor-6

When `USDConstraint::renderScene` failed with a message during the M577 - USDConstraint Node gate, the `error` string from `EffectInstance::evaluateScene` (`Engine/EffectInstanceRenderScene.cpp` ~:174) came back empty, as the test output showed. The message was lost somewhere between the node's failure and the caller. Proposed small milestone: trace where a Scene node's render error is dropped, propagate it into `evaluateScene`'s `error` out-param, and add a gtest using a node that fails with a known message.

### 2026-12-22T09:00:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering ship gate g6 (run 50961390661, bc08e89627, main incl. M513 - MoonRay OIDN Denoiser merged): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (44 s) failed first time and passed on retry. Abort-promptly is new since the OIDN merge; check whether the denoiser pass delays abort.

### 2026-12-22T19:10:00Z — change-request
- refs: none
- From natron-executor-5: the release build's link of `Tests/Tests` was killed again (`ld terminated with signal 9`, runner OOM) in PR CI for M720 - Level-Set Isosurface Display (run 50978136638) and for M567 - USD Light Linking (run 50981956972, after a runner shutdown on attempt 1 and the OOM on attempt 2; rerun). With the entries above for M884, M565 and M367 that is five PRs in a day: the release link of the test binary needs less memory (split the binary, fewer parallel link jobs, or a lighter linker setting) before every PR CI pays a rerun.

### 2026-12-22T09:05:00Z — flake
- refs: none
- from: natron-executor-7
- Same `Tests/Tests` release-link OOM (`ld terminated with signal 9`) in PR CI for F26 - MaterialX Rendering (PR #635, run 50996307730, 1c610513db); rerunning the failed job. Adds to the change-request above.

### 2026-12-22T21:00:00Z — change-request
- refs: M487
- From natron-executor-5: follow-up milestone "Curve Node Export Tile Flag" (F32 - Channel Networks). The user chose (2026-12-22) to keep M487's export flag to the Export and Export Prefix knobs on a curve node's Curve page; a clickable export flag on the node tile in the node graph, which toggles Export and shows the state at a glance, is the follow-up. It touches `Gui/NodeGui*` and so the node-graph GUI bench.

### 2026-12-22T11:20:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (PR #635, run 50996307730, 1c610513db, debug) had first-pass failures that passed on serial retry: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s), `USDRenderMoonRayLooksTest` (timeout 300 s), `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (42.5 s; second time on this branch, see the earlier entry), and `GeoDisplayMarkersTest.ServedFogVolumeGetsAVolumeGuideAtItsPath`. `USDRenderMoonRayDeepTest` failed on both passes (`OpacityOnlyGivesFogTheCoverageOfFull`, then `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore`); both are fixed on main by M958 - MoonRay Deep Fog Test Flakes, which the branch is now merging.

### 2026-12-22T21:40:00Z — change-request
- refs: M490
- From natron-executor-5: follow-up milestone "Curve Audio File Source" (F32 - Channel Networks), blocked on FFmpeg support in the fork (user, 2026-12-22: defer until ffmpeg support). An Audio File curve node (`curve_AudioFile`) decodes an audio file into one curve per audio channel at the file's rate, or with Resample on reduces it to an envelope at the Curve page's rate, and the curve editor draws the waveform under its curves. Natron plays no audio. The fork has no audio decoder today (`tools/ci/local/fetch-assets.sh` leaves FFmpeg out; Native Read excludes OIIO's ffmpeg reader). M490's planner drafted the design (decode cache keyed by path/size/mtime, layout rules, tests, a GUI script); see git history of PLAN/MILESTONES/M490-*.md at the commit "M490 - Channel Sources From Images And Audio: elaborated". Also: M490's board name should drop "And Audio" (now "Curve Sources From Images" under the Curve Network rename), and its Deps should gain M487 (its end-to-end flicker check uses `curve_Export`).

### 2026-12-22T23:00:00Z — change-request
- refs: M635
- From natron-executor-5: follow-up task "Photoshop-saved PSD fixture for layered flatten" (from M635 - Layered Flatten Clipping And Groups, merged without it at the user's request). When the user supplies the Photoshop file described in `build/m635/p4-photoshop-fixture.md`, add it and its stripped copy (`Tests/fixtures/layered/app-saved/make-stripped-fixtures.py`) under `Tests/fixtures/layered/app-saved/`; `LayeredDocsFlatten.EveryAppSavedCompositeMatchesTheFlattenedLayers` picks it up with no code change. Raise the test's minimum file count from 2 to 3.

### 2026-12-22T23:50:00Z — change-request
- refs: none
- From natron-executor-5: flake — `NatronUtilityRasterPart4` failed once and passed on retry in gate run 51054803185 (M488 - Channel Operators And Channel VOP, milestone/m488-curve-operators at 72141d0bab, which touches only curve network code). Same flake seen earlier in M576's gate 3.

### 2026-12-22 — flake: USDRenderMoonRayTest passed only on retry (M572 - Render Region gate)
- type: info
- refs: M572
- from: natron-executor-6

Remote gate run 51068836487 (release, milestone/m572-render-region at 8703947bb6, narrow ctest regex) reported `USDRenderMoonRayTest` failed on the first attempt and passed on retry; watchdog left stall-shard1 logs of test processes that did not finish cleanly. Same family as the recurring MoonRay deep/abort flakes already filed.

### 2026-12-23T01:30:00Z — change-request
- refs: none
- From natron-executor-5: bug — a Geometry Kernel Graph that nothing cooks (not wired to a viewer or output, panel closed) keeps stale generated code and stale inner-node errors, because `generatedCode`/`codeErrorLine` refresh only when its hash is recomputed and hashes are lazy. `geo_kernel_graph_workflow.py` passes only because a viewer pulls on the graph. M488 - Channel Operators And Channel VOP fixed the same problem in `CurveKernelGraph` with a `Node::observeHashMarks` observer that reads its own hash (the `CurveNetFetch` pattern); `GeoKernelGraph` (Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}) needs the same.

### 2026-12-22T17:30:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (run 51042445839, a836501469, green): `NatronUtilityGoldenTest`, `USDRenderMoonRayLooksTest` and `USDRenderMoonRayTest` passed only on retry, the same three as run 50996307730. With M958 merged, `USDRenderMoonRayDeepTest` passed first time.

### 2026-12-23T03:00:00Z — change-request
- refs: none
- From natron-executor-5: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and still failed on rerun in gate run 51099372155 (M488 - Channel Operators And Channel VOP, curve network code only), taking 29975 ms — far past the earlier 1.48 s misses. An abort that takes 30 s may be a real cancel bug in the MoonRay render path rather than a tight bound.

- **2026-12-22 · flake · refs M906, M908** — M578 - Scene Diff Inspector And Writer PR CI 51050833271 (failed-job rerun, debug ctest): `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed (2580 ms); its retry failed `OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` and `OpacityOnlyGivesFogTheCoverageOfFull`. Branch predated M958 - MoonRay Deep Fog Test Flakes; it now has it merged (869f1b3683), so a repeat after M958 is new evidence.

- **2026-12-22 · flake · refs M906, M908** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers gate 2 (run 51114913542, b854ff0388; pyro nodes only, branch predates M958 - MoonRay Deep Fog Test Flakes): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed and still failed on rerun (worstDeep 0.0251 vs bound 0.0231, worstFlat 0.0251 vs 0.0232). Retry-only passes: `USDRenderNodeTest.AConvergedProgressiveNatronUtilityRenderLetsALostGpuRecover`, `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (40707 ms on first attempt).

- **2026-12-22 · flake · refs M906** — from natron-executor-8. F35 main-sync gate (run 51100896661, fa032e51c6, now `feature/f35-pyro`): `USDRenderNodeTest` failed once and passed on retry; everything else green (1569/1569, GUI m885_pyro_forces 53/53).

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers gate 3 (run 51135763322, ad431efc58): `USDRenderNodeTest` failed once and passed on retry; all else green.

### 2026-12-23T05:00:00Z — change-request
- refs: M908
- From natron-executor-5: PR #751 CI run 51096335477 (M484 - Image Kernel Binding And Wrangle, 6a0dd21fa4, debug ctest): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.7 s) and failed again on ctest's retry (23.2 s); `SceneGizmoDragTest.DraggingAnArrowSetsTranslateAsOneUndoableEdit` failed (711 ms) and passed on retry. M484 touches image kernels only. Failed jobs rerun.

- **2026-12-22 · flake · refs M906** — F11 - Texture Painting release GUI gate 51108086498 (after merging main 7a881d251b): `m709_unthreaded_viewer_close` floatPane took 122.1 ms against its 100 ms limit (second time in two F11 gates), and `m224_brush_strokes` [eraser-no-white] failed "the viewer is dark before the stroke" (viewer grey 61,61,61 under the pen) — the clone section just before it passed; m224 passed in the previous F11 gate 51047475038. GUI-only rerun pending.

### 2026-12-22T19:40:00Z — flake
- refs: none
- from: natron-executor-7
- F26 - MaterialX Rendering PR CI (run 51099277018, ff9d1a68f2): the release-link OOM of `Tests/Tests` (`ld terminated with signal 9`) again; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (37.6 s) and `GeoDisplayMarkersTest.ServedFogVolumeGetsAVolumeGuideAtItsPath` passed only on retry.

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M887 - Pyro Shaping Microsolvers gate 2 (run 51158592746, 5948357f9a; pyro nodes only): `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` failed (101 s) and passed on retry.

- **2026-12-22 · flake · refs M906** — PR CI release `Tests/Tests` link killed by runner OOM (`collect2: ld terminated with signal 9`) twice the same day: F11 - Texture Painting run 51108092228 (job 157821041669, 19:00Z) and M578 - Scene Diff Inspector And Writer run 51128447265 (job 157926608142, 20:18Z). Debug legs passed in both. If it recurs, the release Tests link needs less memory (split the binary or limit link parallelism).

- **2026-12-22 · flake · refs M906, M908** — F11 - Texture Painting PR CI 51156556371 (debug ctest, job 158004621090): `USDTexturePaintPrepareTest` and `USDTexturePaintTest` timed out on the first pass and passed on retry; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.8 s) and passed on retry. (`ModalDialogSites` also failed there, but that was a real F11 issue, being fixed.)

- **2026-12-22 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 1 (run 51177802918, 93a405cee7; pyro nodes only): retry-only passes for `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (35201 ms) and `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` (101 s).

- **2026-12-22 · flake · refs M916, M906** — F33 - Graph Diff And Merge PR CI 51147101039 (1359314948, main merged): release `Tests/Tests` link killed by runner OOM (`ld terminated with signal 9`, more M916 evidence); debug ctest `USDRenderMoonRayTest` failed once, passed on ctest's retry.

- **2026-12-23 · flake · refs M906, M916** — from natron-executor-8. M886 - Pyro Dissipate And Diffuse Microsolvers PR CI 51148825981 (36f185861f): release build `ld terminated with signal 9` (runner OOM, rerun); debug ctest retry-only passes for `ParticleSolverGpuGraphTest`, `NatronUtilityGoldenTest`, `USDRenderMoonRayTest`.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 2 (run 51195590373, 430bf6d21d): `USDRenderNodeTest` failed once and passed on retry.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M889 - Pyro Sharpen And Speed Limit Microsolvers gate 3 (run 51210241226, 809b69eded): `NatronUtilityRasterPart4` timed out (300 s) once and passed on retry.
