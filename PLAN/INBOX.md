## Pending

- 2026-12-22 — flake: F11 - Texture Painting release gate (run 51224338280, at 04d6f34e14) failed `m709_unthreaded_viewer_close` floatPane at 137.5 ms against 100 ms (evidence for M983 - Viewer Float Slowdown), and `node_icons_present` again on main's iconless USDMaterialSettings and USDRenderGeometrySettings. refs: M983, M981

### 2026-12-22T23:59:00Z — change-request
- refs: M488, M490
- From the /cat-plan inbox drain of 2026-12-22 (natron-executor-5's entries of 2026-12-22T11:40:01Z and 21:40:00Z): apply the Curve Network rename (user, 2026-12-21) to your two claimed milestone files. M488: heading `# M488 - Curve Operators And Curve VOP`, and "channel" becomes "curve" wherever it means the concept (keep it for image channels). M490: heading `# M490 - Curve Sources From Images`, the same rename, and remove the Audio File source work, which is now M1005 - Curve Audio File Source (a stub blocked on FFmpeg support, outside F32 - Curve Networks). The board name cells, M490's Deps (now M486, M487), F32 - Curve Networks, E26 - Curve Networks, M486, M489, M453 and the decision file are already updated.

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
