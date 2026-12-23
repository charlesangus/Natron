## Pending

- **2026-12-23 · flake · refs M906** — F38 main-sync gate4 rerun (run 51231222598, 4761b9f6e9): `USDRenderMoonRayTest` passed only on retry (fourth time in two days, openmoonray 0dd733a1).
- **2026-12-23 · flake · refs M906** — F38 main-sync gate4 rerun (run 51231222598, 4761b9f6e9): `NatronUtilityGoldenTest` passed only on retry.

- **2026-12-23 · flake · refs M916** — F38 main-sync gate4 (run 51231222598, sync/f38-main-2026-12-22 at 4761b9f6e9): release `Tests/Tests` link OOM (ld signal 9) on the first try; rerun --failed.

- 2026-12-22 — flake: F11 - Texture Painting release gate (run 51224338280, at 04d6f34e14) failed `m709_unthreaded_viewer_close` floatPane at 137.5 ms against 100 ms (evidence for M983 - Viewer Float Slowdown), and `node_icons_present` again on main's iconless USDMaterialSettings and USDRenderGeometrySettings. refs: M983, M981

### 2026-12-23T00:10:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (flake report, refs none): USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1), the third retry-only pass that day. Add it to M906 - Gate Flakes Round 2's MoonRay flake work.

### 2026-12-23T00:11:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (nightly investigation flake, refs none): scheduled Nightly run 51029321573 (main a7513106c6, before M958 landed) failed both jobs on MoonRay tests that also failed their serial retry. Release: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3658/3659, worstDeep 0.0667 vs bound 0.0231 on retry); `USDShaderTweakMoonRayTest` passed on retry. GPU-off: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (:3764) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly`; `USDRenderMoonRayDeepTest` passed on retry. PR CI on main run 51204130608 (debug ctest, after M958): `USDRenderMoonRayTest` failed on retry too, USDRenderMoonRay_Test.cpp:680, abort took 1.66 s against a 1 s bound (AbortOfALargeFrameReturnsPromptly). M857 covered the deep variant of this timing flake; this is the flat one. Add these to M906 - Gate Flakes Round 2.

- **2026-12-22 · flake · refs M916, M906** — F33 - Graph Diff And Merge PR CI 51198126321 (822d93bcfb): release `Tests/Tests` link OOM again (signal 9); debug `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed including ctest retry (same as M563 - USDSetAttribute Tweak Modes run 50890285510); F33 touches no MoonRay code. Re-ran failed jobs.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M887 - Pyro Shaping Microsolvers PR CI (run 51221048147, 1d4bd3ac2c): retry-only passes for `SceneGizmoDragTest` and `USDRenderMoonRayTest`.

### flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (M784 - Viewer Instance Picking gate 3)
- kind: change-request
- refs: M908
- from: natron-executor-5, 2026-12-23

Remote gate run 51240265827 (milestone/m784-viewer-instance-picking dddc356a0b): abort took 1.62 s against the 1 s bound (test 54.5 s); still failed on rerun. Unrelated to the change (viewer picking). Add to M908 - MoonRay First Pass Blocks Cancel's evidence.
- **2026-12-23 · flake · refs M906** — F33 - Graph Diff And Merge PR CI 51198126321 re-run: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed, passed on ctest retry; release `Tests/Tests` link OOM again (M916).

### 2026-12-23T02:10:00Z — info
- refs: M908
- Flake report (natron-executor-4, M906 - Gate Flakes Round 2): debug run 51239301002 on main 93424c738d, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (55.5 s, then 23.8 s on rerun: still failed) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` failed (1806 ms) and passed on retry. Logs: `.worktrees/m906-main/build/remote/debug/ctest-shard2.log`. Evidence for M908 - MoonRay First Pass Blocks Cancel.


- **2026-12-23 · flake · refs M906** — from natron-executor-8. M890 - Pyro Field Wrangle gate 1 (run 51245942904, 46ad5228ca): retry-only passes for `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (122 s) and `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` (79 s); watchdog stall logs in shard 2.

- **2026-12-23 · flake · refs M906** — from natron-executor-8. M892 - Volume Activate, Vector And Precision Ops gate 2 (run 51251496402, ddcc5346ba): retry-only passes for `NatronUtilityRasterPart4` and `USDRenderNodeTest.FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory` (126 s).

- **2026-12-23 · change-request · refs main** — from natron-executor-8. `Tests/gui/node_icons_present.py` fails on items outside F35 (seen on the M892 - Volume Activate, Vector And Precision Ops gate, run 51251496402): `PLUGINID_KERNEL_*`, `PLUGINID_NATRON_GEOKERNELGRAPH` and `PLUGINID_NATRON_PARTICLEKERNELGRAPH` are registered outside a NodeSpec, so the scanner misses them (add them to `NOT_NODESPEC` or teach the scanner their form); and `CardProject25D` has no menu icon. Not yet confirmed against a main-only run.
- **2026-12-23 · flake · refs M908** — from natron-executor-5. M784 - Viewer Instance Picking gate 5 (run 51256258481, b332eb7d28): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (29.3 s test) and failed its retry; unrelated to the change.
