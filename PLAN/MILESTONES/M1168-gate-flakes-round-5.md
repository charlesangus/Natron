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

Scan: `ctest case passed only on retry` warnings across 118 heads 12-28 22:24Z..12-30 14:47Z; GUI scripts have no retry path. Not taken: ParticleGpuBirth/NatronUtilityPointsScene/PhotoFilterPerf (M1096 fixes, recheck in the gate), NativeZDefocusGpu* (M294), branch-only failures, KnobValueChangeCascade (one sighting, watch), Docker pull back-offs (infra).

## Phase 1168.1: Flakes still failing on main

- [ ] M1168.P1.T1 Keep Pyro GPU solves inside the device wait under load
  - size: M
  - files: Tests/SuiteProperties.cmake, Tests/Native/PyroCollision_Test.cpp, Engine/Geo/Pyro/PyroStep.cpp, Engine/Geo/Pyro/PyroPressureGpu.cpp, Engine/Geo/Pyro/PyroProject.cpp
  - approach: Cause is lavapipe slowness under parallel load: one fenced submit per substep (PyroStep.cpp ~521-556) and 200-iteration pressure batches each waited with a fixed 30 s limit (PyroPressureGpu.cpp ~780, PyroProject.cpp ~699); a timeout declares the device lost (Engine/Gpu/GpuRecord.cpp ~1628). Split any submit that can approach the limit into bounded batches (product change; helps low-end GPUs). Add PyroCollisionTest to the core-hogging suites with a long-suite timeout (~900 s) in SuiteProperties.cmake. Keep every assertion and tolerance.
  - verify: gate's normal ctest pass with no PyroCollisionTest retry; debug PR CI green first try.
- [ ] M1168.P1.T2 Collect served volumes again until the index has them
  - size: M
  - files: Gui/GeoDisplay.cpp, Tests/GeoDisplayMarkers_Test.cpp
  - approach: The served-volume refresh returns early when the converted geometry is unchanged (GeoDisplay.cpp ~3594); a first collection that ran before the index saw the volume leaves an empty list forever, and `waitServedVolumeBoxes()` (~5650) waits on an idle reader. Confirm by forcing the order in a test, then key the refresh on the index's volume state too and make the wait cover a pending collection. Check whether the served VDB file can be read before it is complete (:1472 case) and publish only finished files.
  - verify: gate `--repeat-test GeoDisplayMarkersTest:40` with zero failing iterations.
- [ ] M1168.P1.T3 Strokes laid during a pen-up sync store what a synchronous run stores
  - size: M
  - files: Tests/Scene/USDTexturePaint_Test.cpp, the TexturePaintBase pen-up sync code
  - approach: Replace the test's 1500 ms timing with a deterministic hook that holds the pen-up sync mid-write while strokes land; if that reproduces the 22440-texel diff, fix the page hand-off in the product.
  - verify: gate normal pass; release GPU-off PR CI leg first try.
- [ ] M1168.P1.T4 ShaderTweak render helpers report why render() failed
  - size: M
  - files: Tests/Scene/USDShaderTweakRenderers_Test.cpp, the MoonRay/Cycles render helpers it uses
  - approach: Make a false render() print its cause (timeout, abort, no image, delegate error); fix the cause only if it becomes clear.
  - verify: gate normal pass.
- [ ] M1168.P1.T5 Symbolize and fix the PerFrameMetadataTest SIGSEGV
  - size: M
  - files: Tests/PerFrameMetadata_Test.cpp, the product file the stack names
  - approach: Symbolize the frames in job log 163253967945 by disassembling the test binary at the printed offsets (no --debug-symbols rebuild); fix if the cause is clear, else record the stack in this file.
  - verify: gate normal pass.

**Verification gate:** `tools/ci/remote/build.sh fast --tests --repeat-test GeoDisplayMarkersTest:40` — ctest green with no retry of PyroCollisionTest, GeoDisplayMarkersTest, USDTexturePaintSyncTest, USDShaderTweak*, PerFrameMetadataTest, ParticleGpuBirthPart1/2; repeat clean; then PR CI (debug + release GPU-off) green first try.

## Decisions
