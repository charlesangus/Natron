# M1168 - Gate Flakes Round 5

Fix the tests that still pass only on retry after M1096 - Gate Flakes Round 4. Start with a scan of gate and PR CI logs since M1096 merged and work only on what still fails.

Follow-up of M1096 - Gate Flakes Round 4.

## Sightings
- PyroCollisionTest failed and passed on retry in gate 52680955271 (2026-12-30, fast shard 1, branch milestone/m1096-gate-flakes-round-4 on main 2f3be6c8a0). First sighting; F35 - Pyro merged shortly before.
- PyroCollisionTest whole-suite `***Timeout 302.62 sec` in debug PR CI 52664799593 (12-30); case `GroundPlaneClearsVelocityPastItBeyondTheScalarTiles` (PyroCollision_Test.cpp:1022) "submitAndWait: the device work did not finish within 30000 ms" in 52680955271.
- GeoDisplayMarkersTest retried in 52728517549 (`ServedFogVolumeGetsAVolumeGuideAtItsPath`, :1472, `staged.size()` 0), 52664799593 (`AFogVolumePackedTwiceIsDrawnThroughBothInstancers`, :1573, `served->size()` 0), 52652184987, and on main in 52440953668 / 52445135088.
- USDTexturePaintSyncTest `StrokesLaidWhileThePenUpSyncRunsLayAsASynchronousRun` (USDTexturePaint_Test.cpp:8580, 22440 texels differ) in main release GPU-off 52670026094.
- USDShaderTweakMoonRayTest `AValueTweakAndAnImageSwapReachMoonRay` (USDShaderTweakRenderers_Test.cpp:270, render() false, empty log) in 52670026094; USDShaderTweakCyclesTest retried in 52440953668.
- PerFrameMetadataTest SIGSEGV in `KeyedSwitchRendersEachFramesLayout` (phase start) in 52712931645, job log 163253967945, unsymbolized.

- (inbox, natron-executor-networked-1, M1100 PR CI 52662825529 debug, job 163030498810) `ProgressiveRenderTest.AMoonRayRenderPublishesOnlyPassesThatCarryANewImage` (Tests/Scene/ProgressiveRender_Test.cpp:2860): 3 values differ between final frame and one-shot render (value 2036: 0.13867 vs 0.14911); passed on retry. PyroCollisionTest timed out at 300 s, passed alone in 82 s. `Filters/NativeTransformGpuFilterTest` timed out at 310 s, passed alone in 94 s.
- (inbox, natron-executor-7, F56 batch 1 gate 52684947827 release) `USDRenderMoonRayTest.RerunIsIdentical` (Tests/Scene/USDRenderMoonRay_Test.cpp ~1313/1317) failed both attempts at the same pixel (index 1864) with only two values ever seen (0.0691 / 0.0493): each render lands in one of two discrete states. Single-machine MoonRay final renders are progressive-only with atomically summed overlapping passes (M252 decision 2026-11-03). Suggested: compare MoonRay's per-pixel weight/sample-count AOV between renders; if it differs, the read-back takes a frame whose last pass overshot or hadn't finished (HydraRenderImpl.cpp `moonRaySamplesOf` ~554-583, convergence waits ~4457/~4618) or hdMoonray doesn't stop exactly at the sample target. No tolerance loosening.
- (inbox, natron-executor-8, fast gate shard 2 on M1180/M1179) `CacheStressTest.IdentityAcrossScales` (Tests/CacheStress_Test.cpp:1000/1002, mip-1 render nondeterministic: 2560 samples differ, (0,0) R -0.122448 vs -0.146743), passed on retry. First sighting.
- (inbox, natron-executor-8, fast gate shard 1 on M1182) `MtlxParityCyclesTest.RandomNodesMatchTheirReferenceForConstantInputs` SIGSEGV (watchdog signal 11, phase start, after 111 s), passed on retry. First sighting; watchdog stacks in .local/tmp/flake-evidence/mtlxparitycycles-segv-2026-12-30.txt on the natron-executor-8 host.

Scan: `ctest case passed only on retry` warnings across 118 heads 12-28 22:24Z..12-30 14:47Z; GUI scripts have no retry path. Not taken: ParticleGpuBirth/NatronUtilityPointsScene/PhotoFilterPerf (M1096 fixes, recheck in the gate), NativeZDefocusGpu* (M294), branch-only failures, KnobValueChangeCascade (one sighting, watch), Docker pull back-offs (infra).

## Phase 1168.1: Flakes still failing on main

- [x] M1168.P1.T1 Keep Pyro GPU solves inside the device wait under load
  - size: M
  - files: Tests/SuiteProperties.cmake, Tests/Native/PyroCollision_Test.cpp, Engine/Geo/Pyro/PyroStep.cpp, Engine/Geo/Pyro/PyroPressureGpu.cpp, Engine/Geo/Pyro/PyroProject.cpp
  - approach: Cause is lavapipe slowness under parallel load: one fenced submit per substep (PyroStep.cpp ~521-556) and 200-iteration pressure batches each waited with a fixed 30 s limit (PyroPressureGpu.cpp ~780, PyroProject.cpp ~699); a timeout declares the device lost (Engine/Gpu/GpuRecord.cpp ~1628). Split any submit that can approach the limit into bounded batches (product change; helps low-end GPUs). Add PyroCollisionTest to the core-hogging suites with a long-suite timeout (~900 s) in SuiteProperties.cmake. Keep every assertion and tolerance.
  - verify: gate's normal ctest pass with no PyroCollisionTest retry; debug PR CI green first try.
- [x] M1168.P1.T3 Strokes laid during a pen-up sync store what a synchronous run stores
  - size: M
  - files: Tests/Scene/USDTexturePaint_Test.cpp, the TexturePaintBase pen-up sync code
  - approach: Replace the test's 1500 ms timing with a deterministic hook that holds the pen-up sync mid-write while strokes land; if that reproduces the 22440-texel diff, fix the page hand-off in the product.
  - verify: gate normal pass; release GPU-off PR CI leg first try.
- [x] M1168.P1.T4 ShaderTweak render helpers report why render() failed
  - size: M
  - files: Tests/Scene/USDShaderTweakRenderers_Test.cpp, the MoonRay/Cycles render helpers it uses
  - approach: Make a false render() print its cause (timeout, abort, no image, delegate error); fix the cause only if it becomes clear.
  - verify: gate normal pass.
- [x] M1168.P1.T5 Symbolize and fix the PerFrameMetadataTest SIGSEGV
  - size: M
  - files: Tests/PerFrameMetadata_Test.cpp, the product file the stack names
  - approach: Symbolize the frames in job log 163253967945 by disassembling the test binary at the printed offsets (no --debug-symbols rebuild); fix if the cause is clear, else record the stack in this file.
  - verify: gate normal pass.

- [x] M1168.P1.T6 MoonRay final renders converge to one image
  - size: L
  - files: Engine/Nodes/Scene/HydraRenderImpl.cpp (or the hdMoonray sample-target stop), Tests/Scene/USDRenderMoonRay_Test.cpp, Tests/Scene/ProgressiveRender_Test.cpp
  - approach: Diagnose first, read-only: compare the per-pixel weight/sample-count of two renders of the RerunIsIdentical scene (two implicit Cubes, DistantLight, DomeLight, 32x32); find whether the read-back takes a frame before or after the final pass, or whether hdMoonray overshoots the sample target. Then fix the completion wait so every final render reads exactly the target-sample image. Check overlap with natron-executor-7's F56 members before editing HydraRenderImpl.cpp. No tolerance changes.
  - verify: gate `--repeat-test USDRenderMoonRayTest:20` style repeat clean (or the normal pass if the gate repeats Pyro); ProgressiveRenderTest first try.
- [x] M1168.P1.T7 NativeTransformGpuFilterTest runs inside its ctest timeout under load
  - size: S
  - files: Tests/SuiteProperties.cmake
  - approach: Mirror T1's SuiteProperties entry: add Filters/NativeTransformGpuFilterTest to the core-hogging suites with a long-suite timeout (~600 s); it passed alone in 94 s and timed out at 310 s under parallel load.
  - verify: gate normal pass with no NativeTransformGpuFilterTest retry.

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test USDRenderMoonRayTest:1 --repeat-env GTEST_FILTER=USDRenderMoonRayTest.DeterminismProbe --repeat-env NATRON_MOONRAY_DETERMINISM_PROBE=1` (probe output decides T6's fix) — ctest green with no retry of PyroCollisionTest, USDTexturePaintSyncTest, USDShaderTweak*, PerFrameMetadataTest, USDRenderMoonRayTest, ProgressiveRenderTest, NativeTransformGpuFilterTest, ParticleGpuBirthPart1/2; repeat clean; then PR CI (debug + release GPU-off) green first try.

## Decisions
- 2026-12-30: T6 probe in 3b5785d2e9 (DeterminismProbe, opt-in by env; weight RenderVar; executionMode=scalar via setRendererSettings). Gate 1 = run 52778713970 on 3b5785d2e9. The MoonRay fix itself follows from the probe, as a new task or follow-up row.
- 2026-12-30: T6 diagnosis (opus consultant): our completion wait/read-back is sound; each final render reads MoonRay's FINISHED frame (HydraRenderImpl.cpp ~4490; hdMoonray 0c331e5a RenderPass.cc IsConverged, ArrasRenderer.cc 712-717/553-578). Pixel 466 sits one column off the cube silhouette. Remaining causes inside MoonRay: (a) FINISHED image short a sample (fix: mcrt_computation fork, full snapshot on FINISHED, size M), or (b) vectorized execution non-deterministic at the silhouette (fix: scalar mode in the determinism tests; scalar for all final renders is a user call). The gate runs a DeterminismProbe case (weights + scalar vs auto) through the repeat slot; the fix follows from it. PyroCollisionTest is then checked by the normal pass and debug PR CI instead of a repeat.
- 2026-12-30: T1 SuiteProperties + T7 in 751d4c07ed (PyroCollisionTest 900 s; NativeTransformGpuFilterTest 600 s inside the NATRON_GPU block).
- 2026-12-30: T3 re-scoped. The flake was on the GPU-off leg, where no pen-up sync exists (TexturePaintBase.cpp ~6142 is under NATRON_HAVE_GPU), so the test is three CPU strokes vs paintSynchronously(); stored differed by ~1 stroke, rendered matched. Code read ruled out an early read of stored and concurrent store writes. Two unproven hypotheses: a commit refusing adoption (commitStroke ~7197-7262 -> forgetLiveTextureAddress, later rewrites miss), or a catch-up paint after commit publishing pages the store never gets (~6650, ~6330; rewriteFrozenTextures early return ~6908). 6cd777f8f4 adds per-stroke adoption/catch-up/held-rewrite deltas on failure and a stored==rendered check in both runs. Fix waits on a failure that prints them; follow-up row if it recurs.
- 2026-12-30: T1 product part in b43d527890. The long wait was the pressure CG batch (8 iterations per fenced wait, each a full V-cycle of ~290 dispatches, ~2,300 per wait on lavapipe), not the step submit. Now one iteration per fenced wait (control words still read every 8, so results unchanged); solver and project dispatches call chargeWork() so large grids split adaptively; PyroStep flushes before each microsolver. 30 s device-loss limit unchanged. SuiteProperties entry rides with T7. Syntax check OK.
- 2026-12-30: T4 done in 027febf00f (ShaderRenderTestUtils.h: a false render() reports elapsed time, error or "none", plane count/size, delegate warnings, node message). No timeout exists: the helper joins without a limit, so a false return means renderNodePlanesDirect returned false with an empty error.
- 2026-12-30: T5 not fixable from the log: the stack is the watchdog handler, the signal trampoline and a jump to 0x52d25160 (no mapped module), i.e. a call through a dangling function pointer or vtable. It crashed in both the first pass and the retry, ~2 s in, right after Read/Switch node creation following Project::reset; a later run passed in 36 ms. Hypothesis: a global-pool task from the previous test or the reset races the new graph. Needs a core or a --debug-symbols run if it recurs; no task until then.
- 2026-12-30: T2 (GeoDisplayMarkersTest served-volume race) moved to M1177 - Served Volume Refresh Race, blocked on M941 - Geometry Labels Only When Shown, which edits Gui/GeoDisplay.cpp and Tests/GeoDisplayMarkers_Test.cpp. The gate repeats PyroCollisionTest instead.
- 2026-12-30: Gate 1 (52778713970) failed at ctest configure: T7's `Filters/NativeTransformGpuFilterTest` is not a registered name (the suite is instantiated as FiltersFirstHalf/ and FiltersSecondHalf/). Fixed in 3778a42867; branch rebased on main 3cba4c0005; gate 2 follows.
- 2026-12-30: Gate 2 (52800653988 on 3778a42867): normal ctest 1881/1881 with no retries (Pyro, TexturePaintSync, ShaderTweak, PerFrameMetadata, ProgressiveRender, NativeTransformGpuFilter all first try). DeterminismProbe failed before measuring: "the render produced no weight plane". Probe fix in progress; gate 3 reruns the probe.
- 2026-12-30: Probe fix in e851747459: USDRender re-declares the weight layer with the delegate's channel count after the first render, so the probe's cached RGB layer stopped matching from render 1 on; it now declares dataType float, re-reads the layer each render and compares whole weight planes. Gate 3 on e851747459.
- 2026-12-30: CacheStressTest.IdentityAcrossScales (inbox, one sighting) recorded under Sightings as watch-only, like KnobValueChangeCascade: no task this round; the next flake round takes it if it recurs.
- 2026-12-30: Gate 3 (52824719980 on e851747459) green: ctest 1881/1881, no retries; DeterminismProbe OK. Probe at pixel 466, 12 renders per mode: weight 4 in every render and weight planes identical in every pixel (rules out a short FINISHED frame); default mode 11/12 and scalar 6/12 images differ only in low bits, none beyond a half step; the two-state jump did not reproduce. T6 action going to a consultant.
- 2026-12-30: T6 closed as diagnosed, not reproduced (opus consultant). The probe matched RerunIsIdentical's pixel (value 1864 = pixel 466, x 18, y 14, red), fixture, 32x32, pixelSamples 2 and frame 1, but not its render: it added a /Render RenderSettings prim with only a weight RenderVar, requested rgba+weight instead of allPlanes(), and ran on the lavapipe fast gate, not the release gate. Its red (0.0522 default, 0.0650 scalar) matches neither failing state (0.0691 / 0.0493). The failing jumps (0.0198 in RerunIsIdentical; 0.0104 in ProgressiveRenderTest, 0.13867 vs 0.14911) are real discrete states, so the half-step tolerances stay. No product change, and scalar execution is not made the default. The probe is removed before the PR; its code lives at e851747459 (revive with NATRON_MOONRAY_DETERMINISM_PROBE=1, NATRON_MOONRAY_DETERMINISM_RUNS=<n>, NATRON_TEST_PROBE=1 for the machine: line). RerunIsIdentical keeps its listing of every differing value. Follow-up trigger: the same pixel or the same pair of values on any gate; that follow-up first makes the probe render allPlanes()+weight with RerunIsIdentical's settings on the release-gate host, then re-tests (a) a short FINISHED frame and (b) vectorized non-determinism.
- 2026-12-30: Probe removed in 953c552954. PR #906 (draft) opened; review round 1 by Codex.
- 2026-12-30: Review round 1 (Claude opus; Codex exec failed): 5 low findings, 4 fixed in 61bc4e1a85, 1 declined (per-iteration CG waits stay: chargeWork() splits by thread count with a 2^24 floor, which does not bound small V-cycle dispatches on a software device). PR CI 52837920313.
- 2026-12-30: F34 merge (3270b962b5) entangled with this branch (USDRenderMoonRay_Test.cpp shared; Engine/CMakeLists.txt changed): rebased to 526cc61338, gate 4 52838723972 (fast --tests; probe gone), PR CI 52838717259.
- 2026-12-30: MtlxParityCyclesTest SIGSEGV (inbox, one sighting) recorded under Sightings as watch-only; the next flake round takes it if it recurs (ask natron-executor-8 for the stacks then).
- 2026-12-30: Gate 4 (52838723972 on 526cc61338) green: 1897/1897, none of this milestone's suites retried. MtlxParityCyclesTest retried (SIGSEGV in Project::reset -> SceneCaches::appendOpenFileLayerPaths, second sighting today; not in this milestone's list): follow-up row M1188 - Open Layer Scan Reset Crash.
- 2026-12-30: Merged as 2f7c5426ed (PR #906; PR CI 52838717259 green, no retries; main moved disjointly).
