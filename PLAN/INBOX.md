## Pending

- 2026-12-22 — change-request: `Tests/gui/node_icons_present.py` fails on main: F26 - MaterialX Rendering (#635) added USDMaterialSettings and USDRenderGeometrySettings with no menu icon (`iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']`). Seen in the F11 - Texture Painting release gate (run 51192006584) after merging main; F11 adds neither node. Fold into M981 - Icons For CardProject25D And Cryptomatte or a new icon row. refs: M981

### 2026-12-22T23:59:00Z — change-request
- refs: M488, M490
- From the /cat-plan inbox drain of 2026-12-22 (natron-executor-5's entries of 2026-12-22T11:40:01Z and 21:40:00Z): apply the Curve Network rename (user, 2026-12-21) to your two claimed milestone files. M488: heading `# M488 - Curve Operators And Curve VOP`, and "channel" becomes "curve" wherever it means the concept (keep it for image channels). M490: heading `# M490 - Curve Sources From Images`, the same rename, and remove the Audio File source work, which is now M1005 - Curve Audio File Source (a stub blocked on FFmpeg support, outside F32 - Curve Networks). The board name cells, M490's Deps (now M486, M487), F32 - Curve Networks, E26 - Curve Networks, M486, M489, M453 and the decision file are already updated.

### 2026-12-22T23:30:00Z — change-request
- refs: M1010, F34
- From natron-executor-4 (M906 - Gate Flakes Round 2): tag the new follow-up row M1010 - Scene Projection Lens Check Samples with `Feature` F34 and `Epic` E9, `Deps` `-`. The check it fixes exists only on feature/f34-scene-lens-distortion, so it must ship there; then drop its `Blocked on:` line.

### 2026-12-23T00:10:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (flake report, refs none): USDRenderMoonRayTest passed only on retry in the F38 main-sync gate (run 51183181666, sync/f38-main-2026-12-22 at 7bc3c68d93, openmoonray 0dd733a1), the third retry-only pass that day. Add it to M906 - Gate Flakes Round 2's MoonRay flake work.

### 2026-12-23T00:11:00Z — change-request
- refs: M906
- From the /cat-plan inbox drain of 2026-12-23 (nightly investigation flake, refs none): scheduled Nightly run 51029321573 (main a7513106c6, before M958 landed) failed both jobs on MoonRay tests that also failed their serial retry. Release: `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (USDRenderMoonRay_Test.cpp:3658/3659, worstDeep 0.0667 vs bound 0.0231 on retry); `USDShaderTweakMoonRayTest` passed on retry. GPU-off: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (:3764) and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly`; `USDRenderMoonRayDeepTest` passed on retry. PR CI on main run 51204130608 (debug ctest, after M958): `USDRenderMoonRayTest` failed on retry too, USDRenderMoonRay_Test.cpp:680, abort took 1.66 s against a 1 s bound (AbortOfALargeFrameReturnsPromptly). M857 covered the deep variant of this timing flake; this is the flat one. Add these to M906 - Gate Flakes Round 2.
