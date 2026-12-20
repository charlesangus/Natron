## Pending


### info — 2026-12-20 — natron-executor-5
- refs: M513
M513 - MoonRay OIDN Denoiser: dev-image run 50603939639 built the image but failed `check_manifest_drift.sh` because moonray.json still named the old openmoonray commit (fixed 31b9fc4109 — any pin bump must update the manifest's commit field). Gate 1 (run 50609811310): a GeoWrangleGpuTest case passed only on retry.

### info — 2026-12-20 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 6 (run 50589593437): retries on NatronUtilityGoldenTest.TexturedSubdivisionGpu, USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull, NatronUtilityRasterPart4; the new particle_kernel_graph_workflow.py failed 2 script-side checks (generated-code poll before a cook; root-graph lookup without a wait), fixed in 3832819794. Gate 9 (run 50597054096): NatronUtilityRasterPart4 passed only on retry.

### info — 2026-12-20 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 5 (run 50584061577, 4ede013bc7): `NatronUtilityGoldenTest.TexturedSubdivisionGpu` failed after 122 s and passed on retry — the third time in two days (also M324 gates 3 and 5); looks like a timeout-scale flake worth a look. Gate 4 (run 50582929239) failed to compile on the branch's own new file (fixed).

### info — 2026-12-19 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 3 (run 50576482666, 7072b0d0d4): `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed once (1.8 s) and passed on retry; unrelated. Gate 2 (run 50570708714) failed only the branch's own new parity test (fixed).

### info — 2026-12-19 — natron-executor-5
- refs: M483
M483 - Particle Kernel Graph Node gate 1 (run 50568564097, 86c01417aa) failed to compile: a test local named `emit` was erased by Qt's keyword macro (Tests/Native/ParticleKernelGraph_Test.cpp). Fixed in 5fd2755ad4. Branch-only.

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 5 (run 50550285791, d5c976ce86): branch test `NativeSplineWarpGpuTest.MotionBlurDataLayersMatchTheCpu` failed (vector layer 1.1e-5 over the 1e-5 absolute parity tolerance; fixed in 53dd77f85d). Unrelated retries: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (again, after 121 s; also in gate 3) and `NatronUtilityRasterPart4`.

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 4 (run 50542593249, 6ccc0aa10e): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed once (5.3 s) and passed on retry; unrelated to the branch.

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 3 (run 50536294381, 6b801bae82) passed after retries of two unrelated tests: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (failed after 122 s, passed on retry) and `USDComponentThumbnailTest.ASecondWriteThumbnailCancelsTheFirst` (failed in 57 ms, passed on retry). Same gate: gate 2 (run 50527323329) only failed the branch's own new test.

### info — 2026-12-19 — natron-executor-5
- refs: M324
M324 - SplineWarp STMap And IDistort Outputs gate 1 (run 50519781382, ac676c3440): new `NativeSplineWarpOutputsTest` failed 3 cases (cubic STMap/IDistort rebuilds over a guessed tolerance; impulse exact; Black-crop expectations). Fixer on it; branch-only, not on main.

### info — 2026-12-19 — natron-executor-5
- refs: F25
F25 - Overlay Flow gate 8 (run 50488061187, de1ec8f51d): GUI `m201_smear_stroke.py` failed on main's own content: M201 - Trimap Removal's script still read `hardnessSpinbox`/`opacitySpinbox`/`sizeSpinbox`, which M308 - Knob Label Cleanup renamed to `strokeHardness`/`strokeOpacity`/`strokeSize` (the two landed separately). main stays broken for that script until F25 lands (fixed in 68368d679f). `USDRenderMoonRayTest` failed once and passed on retry.

### info — 2026-12-19 — natron-executor-5
- refs: M201
M201 - Trimap Removal PR CI (run 50457116770, debug test job, cb5fdec407): `CacheStressTest.NonHashedKnobSweep` aborted on `Image.cpp:945 Assertion '!bounds.isNull()'` in `pasteFromForDepth` (an M201 paste path; release gates are NDEBUG and never hit it; being fixed on the branch). Same job: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.85 s after abort, limit 1 s), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed, and `NatronUtilityLights` and `USDRenderMoonRayLooksTest` timed out — MoonRay/utility tests under the debug build, likely load-related, to confirm on the re-run.

### info — 2026-12-19 — natron-executor-5
- refs: F25
F25 - Overlay Flow gate 6 (run 50457699216, da299b323c, after merging main's M308 - Knob Label Cleanup): GUI `m434_interact_parity.py` ramp scene failed because M308 renamed Ramp's point labels to "Point0"/"Point1" and the reference still showed "Point 0"/"Point 1". main has the same stale reference until F25 lands (re-recorded in d4c82603ae). GUI `m148_splinewarp.py` "the slid correspondence changes the warp" failed once with no cause found in code (passed before the merge and in M308's own gate); the check now polls for the re-render. If it fails again, it's a real warp/viewer refresh bug.

### info — 2026-12-18 — natron-executor-5
- refs: M491
M491 - Extra Input Picker gate 1 (run 50430366020, eb35f82996): `NatronUtilityRasterPart4` failed and passed on retry (flake). Also: `Tests/gui/classic_graph_shift_drop.py` and `Tests/gui/port_graph_util.py` still build `QMouseEvent` with the deprecated PySide6 overload; any script that checks for Python errors fails on the DeprecationWarning (connection_cycle.py did). Move them to the local+global-position constructor.

### info — 2026-12-18 — natron-executor-5
- refs: M308
M308 - Knob Label Cleanup gate 11 (run 50423679686, commit 1c359b94cf): `RenderIsolation.LoweringParallelRendersMidRenderFinishes` failed and passed on retry (second time today, also in M201 - Trimap Removal gate 8); `USDRenderMoonRayEveryShader1Test` timed out and passed on retry. `KernelGpuCodegenTest.UnsupportedBuiltinsNameThemselves` failed for real (stale parameter name in the test) and is fixed on the branch. Shard 2's first attempt and M201's packaging job were lost to GitHub submodule fetch timeouts (300 s, `SequenceParsing`/`tinydir`).

### change-request — 2026-12-18 — natron-executor-5
- refs: M201
Follow-up from M201 - Trimap Removal review finding 9: `RenderSchedulerConcurrentTest.ViewerAndWriterAtDifferentFramesShareOneEntry` (`Tests/RenderSchedulerConcurrent_Test.cpp`) has no latch. `control()` doesn't apply to Constant or Grade, so nothing makes the viewer and writer renders overlap, and the test can pass with them running one after the other. Put a latched test effect upstream of Grade, or assert overlap with an in-flight counter. Also: gate 8 (run 50422540675) had `RenderIsolation` fail once and pass on retry (flake).

### info — 2026-12-18 — natron-executor-5
- refs: M308
Test failures in M308 - Knob Label Cleanup gate 10 (run 50412291549, commit 3416a71189):
- `Backends/NatronUtilityCancelLatency.AStopCutsTheFrameOfManyMeshesShortWithinTheBound/4` failed, then passed on retry (flake).
- `GeoWrangleParamsTest.CreateParametersPicksTheKnobTypeFromTheFunction` failed: its snippet's `chs("label")` now collides with the renamed built-in label knob.
- GUI `m114_global_undo.py` step 5 again: the 1 key left the viewer unconnected.
The last two are being fixed on the M308 branch.

### info — 2026-12-18 — natron-executor-5
- refs: M201
M201 - Trimap Removal gate 7 (run 50393846163, commit a239798a45): `RenderSchedulerConcurrentTest.ARenderWhoseEntryWasEvictedCachesWhatItCompleted` crashed with SIGSEGV on a worker thread, both on the first run and on rerun. The other 1436 tests and GUI `m201_smear_stroke.py` passed. Being fixed on the M201 branch.

### info — 2026-12-18 — natron-executor-5
- refs: M308
Test failures in M308 - Knob Label Cleanup gate 8 (run 50395323599, commit 2aa661b776):
- `USDRenderMoonRayTest` failed in both ctest shards and on rerun (known MoonRay deep flake).
- GUI `m247_project_user_params.py`: "the Variables header is shown" failed (Variables header not found after the rename).
- GUI `m114_global_undo.py`: "5: the 1 key connected the viewer to Blur2" failed (viewer input None).
The two GUI failures are being fixed on the M308 branch.

### change-request — 2026-12-18 — natron-executor-3
- refs: M317
Two keyer edge behaviours to decide, plus a cleanup, found while writing M317 - Traditional Keyer's problem-pixel tests (ae3c2fcbd3):
- With the default Soft Color inside replace, an untouched pixel with infinite luma comes out with NaN RGB. Should it pass through unchanged, per the scene-linear "values pass through" rule?
- ColorDifferenceKeyer turns a float-max blue pixel into alpha -inf with NaN RGB. Its alpha is unclamped by design, but the RGB is NaN.
- On a blue screen, ColorDifferenceKeyer gives infinite white (and negative infinite white) a NaN alpha, because the colour difference is inf − inf. Should a NaN difference key nothing?
- `boundForKeying` in `Engine/Nodes/Image/ColorMath.h` has no callers, and its comment still refers to "the OpenFX keyers". Delete it.

### 2026-12-18T23:59:00Z — change-request
- from: natron-executor-8
- refs: none
- Follow-up from M888 - Volume Blur And Sharpen (F35 - Pyro / E22 - Simulation And Solvers): `volumeFilterApply` (`Engine/Nodes/Geometry/VolumeFilterOps.cpp`) builds a sparse tile field that also allocates velocity storage it never uses, so filtering a large grid costs extra memory. Let the field be created scalar- or vector-only for filtering, and wire the nodes to the GPU path of `SparseTileFilter` (they run CPU only today). Small task; measure memory on a large grid before/after.

### 2026-12-19T00:30:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `NatronUtilityRasterPart4` failed once and passed on ctest's retry in M471 - Lens Browser Previews' fast gate 50379684734 (c8aff985bb, shard 1). M471 touches the lens browser, LensFlare and packaging, not the Utility renderer. Same suite as earlier timeouts filed for M835 - Gate Flakes And Weak Checks.

### 2026-12-18T22:40:00Z — info
- refs: none
- Flake again in the M477 - Lens Cross-Section Panel remote gate (run 50390289145, fast), which touches no USD or render-viewer code: `USDRenderViewerRefineTest.AnEngineLostTwiceRendersTheFinalSamplesWithAWarning` at `Tests/Scene/USDRender_Test.cpp:4341`, 57 refine samples where 64 were expected. Same viewer refine flake already filed; add the occurrence.

### 2026-12-19T01:40:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` failed on both attempts (including ctest's retry) in M950 - Background Take Thumbnails' fast gate 50410443192 (8a98ef6e58, shard 2). M950 and the F45 - Photo Library fixes under it touch no MoonRay or deep code. This is the same MoonRay deep family as the earlier entries for M835 - Gate Flakes And Weak Checks.

### 2026-12-19T01:30:00Z — change-request
- refs: M482
- from: natron-executor-2
- body: Test failure in the M482 - Geometry VOP Node gate g20 (run 50396462224, 9e833ea57f): `KernelCodegenTest.LoopPairsAreCreatedNamedWiredAndPlaced` failed both attempts — a stale expectation (End below Begin) after kernel loop pairs moved to left-to-right placement. Fixed in the lane; no main-side action.

### 2026-12-19T01:20:00Z — info
- refs: M563
- Test failures (natron-executor-1): gate run 50411243449 on milestone/m563-usdsetattribute-tweak-modes (c1eb2d3a27, rebased on the F38 branch), release, shard 2. (1) `SetAttribute3DTest.AMissingAttributeUnderAnUnloadedPayloadSaysSo` — new M563 test; `/World/*` does not match a prim holding an unloaded payload ("1 unloaded branches not searched"), so the node passed through; being fixed on the branch. (2) `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` — USDRenderMoonRay_Test.cpp:3516, `worstDeep` 0.0140756 > `1.5 * repeatDeep + 2e-3` = 0.0125259 (two Full renders differed by 0.0070); unrelated to M563, looks like a noise-tolerance flake in the MoonRay deep test.

### 2026-12-19T02:10:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.FogBehindAPresenceCardHeldOutByACardMatchesTheFlatRenderOfTheCutFog` failed on both attempts in M471 - Lens Browser Previews' fast gate 50418501895 (a82cb02387, shard 1). M471 touches no MoonRay or deep code. Same MoonRay deep family, for M835 - Gate Flakes And Weak Checks.

### 2026-12-19T02:50:00Z — change-request
- refs: none
- from: natron-executor-7
- New milestone for F31 - Lens Flares / E24 (found by M471 - Lens Browser Previews). LensFlare traces no visible ghosts for wide fisheyes with a small entrance pupil behind a large front element. The ghost preprocess grid (`initialGrid`, `Engine/Optics/LensFlareGhosts.cpp:164-178`, 16 rings from `kPreprocessDivisions`, `LensFlareGhosts.h:87`) spreads over the whole front surface, and `raysInsideGhost` (~216) keeps only rays inside the stop. So when the pupil is under about 1.4x the ring spacing, almost no rays pass and the ghosts vanish. In the package-time thumbnails (gate 50418501895), Canon EF8-15, Kinoptik Super-Tegea 1.9mm and Tegea 5.7mm, both Nikon Fisheye-Nikkor 6mm, Olympus OM Zuiko 8mm and Sigma 8mm F3.5 render only the light, with no ghost pixels at all. Every working lens has a pupil-to-ring-spacing ratio of at least 1.48; every failing one is at most 1.40. Suggested fix: in `preprocessGhosts`, when too few default-grid rays pass the stop, find where the light's beam actually crosses the front surface (scan along and across the light direction) and seed the grid there, or seed it from the entrance pupil's projection. Keep the GPU path and `NativeLensFlareGpu_Test.cpp` (~430, which builds grids with `initialGrid`) on the same grids. Verify by rendering those lenses and re-recording LensFlare goldens only where output legitimately changes. Probe scripts are in `.worktrees/m471/build/m471-probe/` on natron-executor-7's host.

### 2026-12-18 — infra: release link OOM in PR CI (natron-executor-6)
- refs: M579
- PR CI run 50407567114 of M579 - USD Value Clip Sequences, job "Build · release": `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests (runner OOM). Rerun with --failed.

- **2026-12-18 · info · refs: M477** — Gate run 50417892619 (M477 - Lens Cross-Section Panel, 0e6b2af109): `Tests/gui/m463_lens_browser.py` failed "the browser lists the whole database: 994 lenses". Real bug: the browser's focal-length filter hid Nikon 120mm f4.5 Gugutto Macro (paraxial EFL −82.65 mm) at the default lower bound 0. Fixed on the M477 branch in d92050f004 (`Gui/LensBrowser.cpp`); the F-Number lower bound has the same shape but no lens trips it today.

### 2026-12-18 — infra: release link OOM in PR CI (natron-executor-6)
- refs: M579
- PR CI run 50407567114 of M579 - USD Value Clip Sequences, job "Build · release": `collect2: fatal error: ld terminated with signal 9 [Killed]` linking Tests/Tests (runner OOM). Rerun with --failed.

### 2026-12-19T02:20:00Z — info
- refs: M563
- Flake (natron-executor-1): gate run 50426735009 on milestone/m563-usdsetattribute-tweak-modes (17426000c3), release, shard 2: `NatronUtilityRasterPart4` failed once and passed on retry. Unrelated to M563 - USDSetAttribute Tweak Modes.

- **2026-12-18 · info · refs: M477** — Gate run 50426875492 (M477 - Lens Cross-Section Panel, d92050f004): the Test job's "Run ctest suite" step hit its 45-minute cap at 1348/1352 with no failing test (last running: NativeDenoiseProfiledReferenceTest; NativeDenoiseProfiledGpuTest took 86 s). The previous gate finished all 1350 inside the cap; the ctest leg is close enough to the limit that a slow runner trips it. Re-ran the failed jobs.

- type: change-request
  refs: M888
  date: 2026-12-18
  body: Test failures from M888 - Volume Blur And Sharpen gate 2 (run 50419329033): ctest VolumeFilterNodesTest.BlurKeepsTheGridMetadata (output grid named "value", input name lost); GUI f22_vdb_menu.py (pyro nodes listed in the VDB menu) and node_icons_present.py (five pyro nodes iconless) on the feature/f35-pyro base. Being fixed on the M888 branch / expected resolved by M881 - Pyro Toolbar Group.

### 2026-12-19T07:40:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `RenderIsolation` failed once and passed on retry in M471 - Lens Browser Previews' fast gate 50433718835 (616e3d0c60, shard 1). Unrelated to M471's change. For M835 - Gate Flakes And Weak Checks.

### 2026-12-19T05:10:00Z — info
- refs: M563
- Flake (natron-executor-1): PR CI run 50434235791 (PR #715, M563 - USDSetAttribute Tweak Modes, 17426000c3), debug ctest: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (USDRenderMoonRay_Test.cpp:644; 18985 ms, rerun 41419 ms). Unrelated to M563, which touches no render code; same test is in the M678 repeat-run findings. Re-ran the failed job.

### 2026-12-19T09:30:00Z — change-request
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderViewerRefineTest` failed once and passed on retry in M948 - Renderer Material Settings Node's fast gate 50438421849 (785bf6ba2a, shard 2). Same test already filed from F45's gate. For M835 - Gate Flakes And Weak Checks.

### 2026-12-19T06:30:00Z — info
- refs: M590
- Flake (natron-executor-1): gate run 50448330547 on milestone/m590-non-modal-notifications (b064c67003), fast, shard 1: `WarpChainAbortLatencyTest` failed once, passed on retry. Unrelated to M590 - Non-Modal Notifications.

- **2026-12-19 · info · refs: M477** — Gate run 50441692965 (M477 - Lens Cross-Section Panel, a1a3b9db93): the ctest leg hit the 45-minute step cap for the third run in a row at 1348/1352, all passing. Never reached: NativeDenoiseProfiledReferenceTest (174 s on the last full run), NativeLoopFoldGpuTest, NativeVectorGeneratorGpuTest, StagedImageEffectTiming. The full suite took 40.6 min on 2026-12-18, so the fast ctest leg needs a higher cap or a split; it is no longer a one-off.

### 2026-12-19T06:45:00Z — info
- refs: M563
- Flakes (natron-executor-1): PR CI run 50434235791 attempt 2 (PR #715, M563 - USDSetAttribute Tweak Modes, debug): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.588 s vs < 1 s, again), `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` (worstDeep 0.0737 vs 0.0231; two Full renders differed by 0.0141), `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples`. M563 touches no render code; its release gate passed all MoonRay tests. Re-ran the failed job (attempt 3).

- type: change-request
  refs: M891
  date: 2026-12-19
  body: Test failures from M891 - Volume Visualize gate 1 (run 50450669653): flake USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples (USDRender_MoonRay_Test.cpp:3623) failed then passed on retry; GUI m891_volume_visualize.py died on a deleted PySide QWidget (script bug, fixing on the branch); node_icons_present.py reports Cryptomatte plus the five pyro nodes iconless.

- type: change-request
  refs: none
  date: 2026-12-19
  body: On main, Tests/gui/node_icons_present.py likely fails since M290 - Native Cryptomatte Keyer (#694): the Cryptomatte node has no menu icon and is not in KNOWN_MISSING. Either add an icon for Cryptomatte or list it there. (Seen on the F35 branch, which is synced to main; fixed there by listing it.)

- type: change-request
  refs: M888
  date: 2026-12-19
  body: VolumeBlur/VolumeSharpen (M888 - Volume Blur And Sharpen) now deep-copy each filtered grid twice to keep the input's active voxels and ignore inactive values; peak memory roughly triples per grid on large volumes. Rework to a single copy (e.g. filter into the tile field from active values only and write back into one copy) when the nodes move to the GPU path.


### 2026-12-19T09:00:00Z — info
- refs: M590
- Flakes (natron-executor-1): gate run 50468559031 on milestone/m590-non-modal-notifications (19dcfa5755), fast: `NatronUtilityGoldenTest` (shard 1) and `USDRenderMoonRayTest` (shard 2) each failed once and passed on retry. Unrelated to M590 - Non-Modal Notifications.

### 2026-12-19T15:40:00Z — change-request
- refs: F45
- from: natron-executor-7
- Follow-up (diagnosability): the photo thumbnail renderer sends its NatronRenderer child's stdout and stderr to the null device (`Engine/Photo/PhotoThumbnailRenderer.cpp` ~814). After the F45 main merge, the child died at startup on a renamed `--setting` (main's knob-label cleanup renamed `noRenderThreads`/`gpuComputeMode`). The only symptom was "failed to start several times in a row", with the cause thrown away, and finding it took a code read. Forward the child's stderr, rate-limited, to the GUI's error log or the job's failure message. Also consider a test that launches the real child with the production arguments, so a renamed preference fails ctest by name.

### 2026-12-19T10:20:00Z — info
- refs: M590
- Infra (natron-executor-1): PR CI run 50477620667 (PR #724, M590 - Non-Modal Notifications), job "Build · release": linking `Tests/Tests` died with `ld terminated with signal 9 [Killed]` (runner OOM). Not a code failure; re-running the failed job.

- **2026-12-19 · info · refs: M497** — Gate run 50485806696 (M497 - Lens Schema And Camera Authoring, 38c6bbf46a): `KnobLabelsTest.LabelsMatchScriptNames` failed on USDCamera's new lens knobs. The shared lens-model knobs carry LensDistortion's exempted labels, and the group label didn't match `lensDistortionGroup`. Fixed on the branch in 5986095da8. Run 50482103946 before it failed to compile `SceneLens_Test.cpp:737` (old gtest, no AssertionResult from a UsdGeomCamera); fixed in 38c6bbf46a.

- type: change-request
  refs: M888
  date: 2026-12-19
  body: Flakes in PR CI (debug ctest) for M888 - Volume Blur And Sharpen, run 50473051921 attempt 1, unrelated to the change: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (USDRenderMoonRay_Test.cpp:644, abort took 1.34 s vs < 1 s under debug) and USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore (:3517-3518, noise 0.0251 vs bound 0.0231/0.0232). Re-ran failed jobs.

- type: change-request
  refs: M891
  date: 2026-12-19
  body: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed again in PR CI (debug ctest) for M891 - Volume Visualize, run 50469577702 attempt 1: abort took 1.25 s vs < 1 s (USDRenderMoonRay_Test.cpp:644). Second F35-branch PR in a row (M888 run 50473051921 hit 1.34 s), so this looks systematic under debug, not a one-off; the 1 s bound may need a debug allowance or the abort path a look. Re-ran failed jobs.

- **2026-12-19 · info · refs: F13** — Gate run 50479254955 (main merged into F13 - ZDefocus Rework on sync/f13-main-20261219, 2af4fb6edc) had two failures. `KnobLabelsTest.LabelsMatchScriptNames` rejected ZDefocus/Defocus `caRedBlue`/`caGreenMagenta` ("CA …" labels) under main's label check; fixed with exemption lines in 88f5d4ebb9. `NatronUtilityGoldenTest` failed once (138.96 s) and passed on the in-job retry, so it is a flake.

### 2026-12-19T14:00:00Z — info
- refs: F38
- from: natron-executor-7
- M568 - USD Render Geometry Settings moved from F38 - Scene Authoring And Lighting to F26 - MaterialX Rendering (user, 2026-12-19), with natron-executor-7 claiming it. F26 needs the MoonRay/Cycles per-object settings before its next UAT. M494 - Delegate Subdivision is already done on main, so nothing else moved. F38's ship no longer includes M568.

- **2026-12-19 · info · refs: F13** — `feature/f13-zdefocus-rework` now has main merged in (88f5d4ebb9; it was 49 commits behind). The merge conflicted in `.git-hooks/pre-commit`, `Engine/EffectInstance.cpp`, `Engine/Gpu/GpuDevice.{h,cpp}` and `Tests/CMakeLists.txt`. Its gate (run 50495121156) was green: ctest 1487/1487, m463 24/24, m477 39/39, m292 137/137. Open F13 lanes (M478 - Cinema And Vintage Lens Prescriptions, M294 - ZDefocus Engine Revisit) should rebase or merge onto it.

### 2026-12-19T12:00:00Z — info
- refs: M590
- Flakes (natron-executor-1): PR CI run 50477620667 (PR #724, M590 - Non-Modal Notifications), debug Test job: `NatronUtilityGoldenTest`, `NatronUtilityLights` (timeout), `USDRenderMoonRayLooksTest` (timeout), `USDRenderMoonRayTest`, `USDRenderMoonRayDeepTest` failed first time; all 5 passed on retry and the job is green.

### 2026-12-19T14:30:00Z — change-request
- refs: M564
- Follow-up from M564 - USDConfigurePrim Node (natron-executor-1): the Scene Graph panel ignores USD `hidden` metadata (`Gui/SceneGraphModel.cpp` / `Gui/SceneGraphPanel.cpp` never read `UsdObject::IsHidden`). USDConfigurePrim's Hidden toggle authors `hidden`, which is meant to hide a prim in scene-graph trees while the viewer still draws it. New milestone "Scene Graph Honours Hidden Metadata": hide (or dim, with a "Show Hidden" toggle in the panel) prims whose composed `hidden` is true; GUI check that a USDConfigurePrim Hidden edit removes the prim from the panel and the toggle shows it again.

- **2026-12-19 · info · refs: M498** — Remote build run 50512588152 (M498 - LensDistortion From Scene, 0a1ce23806) failed before building: the "Build · fast" job hit "Docker pull failed with exit code 1" starting the job container. Infrastructure, not code; relaunched.

### 2026-12-19T18:30:00Z — change-request
- refs: M568
- from: natron-executor-7
- Follow-up: MoonRay renders of camera projections warn "MoonRay could not render these prims as authored" for Natron's own `natronProjectionFrame` and `natronProjectionFrameColumn0..2` primvars when there is no frame hold (seen in gate 50513242381, shard 1, in a passing projection test). `MoonRayAovs.cpp` `isBenignNotice()` only exempts frame-hold primvars. Decide whether these Natron-internal primvars should be exempt as well (or not authored when unused), so the user doesn't get a spurious warning.

### 2026-12-19T18:30:00Z — info
- refs: none
- Flakes (natron-executor-2), M482 - Geometry VOP Node PR CI 50501220747 (9c484e6b20, main 974181dd9e merged), Test job, both passed on ctest's serial retry: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` (120 s, `Tests/Scene/NatronUtilityGolden_Test.cpp:451`) and `NatronUtilityLights` (300 s suite timeout; 41 s on retry). M482 touches no utility-renderer code. Same run: `KernelParameterTest.EveryTypeFillsItsKernelParameter` failed both attempts — M482's own, after the main merge; being fixed in the lane.

- **2026-12-19 · info · refs: M498** — Gate run 50512965154 (M498 - LensDistortion From Scene, c2ce7d2a88). Branch failures being fixed: `NativeLensDistortionTest.KnobsAndInputs` (now 3 inputs), `NativeLensDistortionSceneTest.SceneLensMatchesTheKnobsOnTheGpu`, and two m498 GUI-script checks that compared labels to choice ids (fixed in e416fd93ea). Flakes that passed on the in-job retry: `NatronUtilityGoldenTest` (139.9 s; also flaked in run 50479254955), `NatronUtilityRasterPart4` (300 s timeout, retry 93.5 s), `USDRenderMoonRayDeepTest` (USDRender_MoonRay_Test.cpp:3562).

### 2026-12-19T15:30:00Z — info
- refs: M564
- Flake (natron-executor-1): gate run 50517698951 on milestone/m564-usdconfigureprim-node (95fef03b2d), fast, shard 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed both attempts (1.121 s vs < 1 s). M564 - USDConfigurePrim Node touches no render code; same flake as in M563 - USDSetAttribute Tweak Modes PR CI.

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Test failures from M897 - MoonRay In-Memory VDB Maps gate 3 (run 50520277813): MoonRayVdbMapRenderTest (all three render black), ShaderAuditTest.EveryShaderHasEveryManifestAttributeWithItsDefault, KnobLabelsTest.LabelsMatchScriptNames — being fixed on the branch; USDRenderNodeTest flaked (passed on retry).

- **2026-12-19 · change-request · refs: M498** — Make stage borrowing from `SceneQueryPool` cancellable. `SceneQueryPool::borrow` (Engine/Nodes/Scene/SceneQueryPool.h:119) takes no cancellation token, so a render that is aborted while a stage is being composed or loaded waits for that to finish. Every scene consumer borrows this way: USDRender, GeoCameraProjection, USDLensDistortion, and LensDistortion with Model Source = Scene, added in M498 - LensDistortion From Scene. Raised in the PR #728 review. Goal: pass the render abort into borrow and the stage sync/load so an aborted render returns promptly (renders cancel fast).

- type: change-request
  refs: M891
  date: 2026-12-19
  body: PR CI for M891 - Volume Visualize (run 50502882253, debug) failed on KnobLabelsTest.LabelsMatchScriptNames (pyro knobs on the F35 branch vs main's new label test; fix in progress on fix/f35-pyro-knob-labels), USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (third debug failure of the 1 s abort bound, see the earlier entry), and NatronUtilityGoldenTest.TexturedSubdivisionGpu (122 s, new — check whether it is a timeout under debug/lavapipe).

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Flakes in M897 - MoonRay In-Memory VDB Maps gate 4 (run 50528395892): NatronUtilityRasterPart4 and USDRenderNodeTest (FreeGpuMemoryReleasesAProgressiveNatronUtilityRendersGpuMemory, 90 s) — the latter passed on one retry and failed on another this session; worth a look.

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Deferred from the M897 - MoonRay In-Memory VDB Maps review (PR #730). (1) Time-varying graph VDBs over a USD export frame range: the natronvdb URI is authored once per layer edit, so USDWrite freezes a graph VDB at one frame; write one sidecar per frame (time samples on the texture input) with a two-frame USDWrite test. Per-frame authoring of time-varying graph VDBs over a USD export range (with a two-frame USDWrite test) is separable follow-up work on the export path. (2) A bound-volume map whose grid_name is absent from the volume's field files should warn on the node (Scope edge case); belongs in DelegateSupport::volumeWarningText once it can detect MoonRay bound-volume maps. A grid_name check for bound-volume maps against the volume's field files belongs in DelegateSupport::volumeWarningText and needs MoonRay bound-map detection there; separable follow-up. (3) USDWrite's sidecar .vdb write cannot be cancelled: writeScene has no abort hook.

### 2026-12-19T21:40:00Z — info
- refs: M835
- from: natron-executor-7
- Flake: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed once and passed on retry: `worst` 0.117444 > 0.01 at USDRenderMoonRay_Test.cpp:3391. Gate run 50532527660, M568 - USD Render Geometry Settings (60f630f4bb, fast). M568 doesn't touch deep or fog code.

### 2026-12-19T19:30:00Z — change-request
- refs: M569
- Follow-up from M569 - USDInline Node (natron-executor-1): nodes that anchor relative paths to the project directory (USDInline's text, and every `SceneNodeAuthoring::getAnchoredFilePath` caller) are not invalidated when the project path changes (Save As, or the first save of an unsaved project); the viewer keeps resolving against the old directory until something else changes. New milestone "Project Path Change Invalidates Anchored Nodes": an engine-wide project-path-changed notification that invalidates nodes whose cache key includes the anchor directory, with a test that a Save As to another directory re-resolves a relative sublayer.

- **2026-12-19 · info · refs: M498** — PR CI run 50531454550 (PR #728, M498 - LensDistortion From Scene, a85c2aa1d7) failed in debug: 11 tests aborted on `KnobTypes.cpp:993` (`!newEntries[i].id.empty()`). The branch's USDLensDistortion Source Node menu had an empty "None" id; the remote fast gates are NDEBUG and missed it. Being fixed on the branch. Flakes in the same run: `NatronUtilityGoldenTest` failed (139.5 s, third time today); `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, then passed on retry.

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Flake in M897 - MoonRay In-Memory VDB Maps gate 6 (run 50543524062): USDRenderMoonRayDeepTest failed once and passed on retry (seen before in M891 - Volume Visualize gates).

- type: change-request
  refs: M897
  date: 2026-12-19
  body: Follow-up from M897 - MoonRay In-Memory VDB Maps review round 2. hdMoonray never deletes MoonRay objects, so when a volume is rebound to another material, the dropped bound-volume material copy keeps its OpenVdbMap and loaded grid until the render engine is torn down (grows with rebinding edits, not frames). Fix in the hdMoonray fork: on material/sprim removal, clear the bound maps (or reuse freed rdl objects) so their grids are released. Also verify in a long-lived session (no cache clearing between renders) that editing a volume reloads its bound map in place via the texture key.
- Flakes (natron-executor-3): PR CI run 50536727588 (PR #712, M317 - Traditional Keyer, 01985187ae), debug ctest: `NatronUtilityGoldenTest.TexturedSubdivisionGpu` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed, both unrelated to the keyers and already known. The same run's `KnobLabelsTest.LabelsMatchScriptNames` failure was real (stale ChromaKeyer exemption) and is fixed on the branch.

- type: change-request
  refs: M897
  date: 2026-12-19
  body: M897 - MoonRay In-Memory VDB Maps gate 7 (run 50550878598) failed USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples twice at exactly 0.125 (limit 0.01) and OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore once (0.074); USDRenderNodeTest passed on retry. The deep suite also flaked in gate 6 and in M891 - Volume Visualize gates. Code reading found no path from the M897 changes to that plain-volume scene; gate 8 re-checks. If it recurs, compare against the feature branch before calling it a flake.

### 2026-12-19T22:00:00Z — info
- refs: M222
- Test failure (natron-executor-2), M222 - User Control Of GPU Placement gate m222-g2 (run 50558803418, 7b02c14412): release build failed at `Engine/Node.cpp:537` — `GPUContextPool` used without including its header. Lane's own bug, being fixed in the lane.

- **2026-12-20 · info · refs: M498** — Flakes in PR CI run 50546667954 (PR #728, M498 - LensDistortion From Scene), all passed on retry: `NatronUtilityGoldenTest` failed (156.9 s, fourth time in a day); `NatronUtilityLights` timed out (300 s; retry 41.7 s); `USDRenderMoonRayTest` failed (143 s); `USDRenderMoonRayLooksTest` timed out (300 s; retry 128.9 s).

- **2026-12-20 · change-request · refs: M498** — Test LensDistortion's overlay point map and warp-chain concatenation with Model Source = Scene. Merging main (F25 - Overlay Flow) into F34 - Scene Lens Distortion made `prepareOverlayMap` and `getInverseWarpMap` in LensDistortion.cpp use the scene lens; neither path is tested in Scene mode. Also decide whether a scene-lens error inside a concatenated chain should fail the consumer rather than render black. Today the chain reads no source and the error shows only on LensDistortion, because `canChainSource`/`canOfferInverseWarp` are const and the scene model needs non-const resolution.

- type: change-request
  refs: none
  date: 2026-12-19
  body: USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples (worst 0.125 vs 0.01) and OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore also fail on M882 - Pyro Microsolver Interface gate 3 (run 50560594597), a branch with none of the MoonRay VDB-map code, so the M897 - MoonRay In-Memory VDB Maps failures are not that milestones. Both reproduce on the feature/f35-pyro base (which carries recent main merges); check whether main itself fails them before deciding flake vs regression.

### 2026-12-19T21:00:00Z — flake
- refs: M573
- M573 - USDLightMixer Node fast gate (run 50561731861, 384661e451): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (render() returned 1.055 s after the abort, limit 1 s) and `USDRenderMoonRayDeepTest.VolumeCompressionResMergesFogSamples` (worst 0.1016 vs 0.01) failed; the deep test passed on retry, the abort test failed its rerun too. Both seen before in M563/M564 runs; no MoonRay code touched by this lane beyond a new mute test, which passed.

- **2026-12-20 · info · refs: M498** — Flake: `NatronUtilityRasterPart4` timed out (300.8 s) and passed on retry in remote gate run 50561528018 (F34 - Scene Lens Distortion main merge). It also timed out in run 50512965154 on 2026-12-19.

- type: change-request
  refs: M882
  date: 2026-12-19
  body: Deferred from the M882 - Pyro Microsolver Interface review (PR #734): let the GPU memory pool evict and later re-upload cached pyro side-input buffers (the GPU field type cannot mark its buffers evictable yet, and eviction must protect buffers a running solve is using). Also: the side-input cache holds no reference to a GpuRuntime; each runtime must outlive the cache (documented in PyroSideInputCache.h) — revisit if runtimes can be torn down while a solver lives.

- **2026-12-20 · info · refs: M499** — Flake: `USDRenderMoonRayDeepTest` failed (25.9 s) and passed on retry in remote gate run 50571689480 (M499 - Scene Lens In Projection Nodes, bfccb937d1). It also failed in run 50512965154 on 2026-12-19.

- **2026-12-20 · info · refs: M879, M500** — M500 - USDProject3D Lens Maps (natron-executor-4) is making small additive edits in `Engine/Nodes/Scene/LiveTextureStore.{h,cpp}` (a lens-map `LiveTextureSource` kind, baked in `prepare()`) and `Gui/SceneViewport.cpp` (prepares downstream lens-map sources in the sync worker). M879 - Texture Painting UAT Round 2 also lists these files. Expect textual conflicts only; whichever lands second resolves them.

### 2026-12-19T22:40:00Z — flake
- refs: M573
- M573 - USDLightMixer Node release gate (run 50568191992, 2da14da3b0): `NatronUtilityRasterPart4` failed in shard 1 and passed on retry. The lane touches no utility/raster code.

- type: change-request
  refs: M897
  date: 2026-12-19
  body: PR CI for M897 - MoonRay In-Memory VDB Maps (run 50560112893) failed in Build · release: linking Tests/Tests killed (ld signal 9, runner OOM). Infra, not code; reran failed jobs.

- **2026-12-20 · info · refs: M499** — Flake: `USDRenderMoonRayTest` failed and then passed on retry (58.3 s) in PR CI run 50574807367 (PR #735, M499 - Scene Lens In Projection Nodes).

- **2026-12-20 · info · refs: M500** — Gate run 50578353521 (M500 - USDProject3D Lens Maps, e04a1f14ff). `USDWriteProjectionTest.ABakedProjectionThroughALensBakesTheLensIntoItsUVs` failed because it expected 4 UVs and the mesh has 256; this is a branch test bug and is being fixed. Flake: `Rows/EdgePolicyMatrixTest` timed out (300.2 s) and passed on retry.

### 2026-12-20T05:00:00Z — info
- refs: none
- Flake (natron-executor-2), M222 - User Control Of GPU Placement gate run 50577985105 (220e3eb970): `NatronUtilityRasterPart4` failed in ctest shard 2 and passed on retry. M222 touches no utility-renderer code.

### 2026-12-20T03:30:00Z — change-request
- refs: F26
- from: natron-executor-7
- **Bug (viewer freeze on renderer switch).** On the F26 - MaterialX Rendering build (f947f95435), running the GUI under local Xvfb with the shader ball, switching the 3D viewer's renderer from Cycles to MoonRay while Cycles was at 30/64 samples left the viewer stuck on "30 / 64 samples" for 240 s. The MoonRay result never appeared, and the frame still showed the Cycles image. Seen once; not reproduced since (later runs let each render finish before switching). This breaks "UI stays responsive, renders cancel fast". Reproduce with the scripts in `.local/tmp/f26-shots/` (run.sh, scripts/ball.py): switch the renderer mid-render several times, and check whether it happens on main too.
- **Minor, from the same screenshots:** the MoonRay render with denoise on still looks grainy at 3 pixel samples (check that denoise is applied). There is also an unexplained dark arc at the top right of the Cycles shader-ball render with camera visibility off (`.local/tmp/f26-shots/out/geomset/f26_geomsettings_cycles_camera_off_render.png`).

- **2026-12-20 · info · refs: M500, M499** — Flakes in gate run 50583799830 (M500 - USDProject3D Lens Maps), all passed on retry: `USDRenderMoonRayDeepTest` failed (34.9 s; third time in two days); `Rows/EdgePolicyMatrixTest` timed out (300 s; second time today); `NatronUtilityRasterPart4` timed out (300 s; third time); `CardProject25DGpuTest` timed out (300.3 s). `CardProject25DGpuTest` gained scene-lens GPU tests in M499 - Scene Lens In Projection Nodes, so check whether it now runs close to the 300 s limit.

- **2026-12-20 · info · refs: M500** — Flakes in gate run 50589758277 (M500 - USDProject3D Lens Maps, dab818e478), both passed on retry: `RenderIsolation` failed (1.7 s); `USDRenderMoonRayDeepTest` failed (24.5 s; fourth time in two days).

- **2026-12-20 · info · refs: M500** — PR CI run 50594338145 (M500 - USDProject3D Lens Maps): the release build was killed while linking `Tests/Tests` (`ld terminated with signal 9`, runner out of memory). It is an infrastructure failure, not a code failure; the failed jobs are being re-run.

### 2026-12-20T02:50:00Z — flake
- refs: M569
- M569 - USDInline Node PR CI (run 50586776084, 99873d7a96): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed; the lane touches no MoonRay code. Rerunning the failed job.

### 2026-12-20T03:40:00Z — flake
- refs: M590
- M590 - Non-Modal Notifications release gate (run 50587448289, 7a81109fa3): `USDRenderMoonRayTest` failed in shard 2 and passed on retry; the lane touches no MoonRay code.

### 2026-12-20T03:55:00Z — flake
- refs: M563
- M563 - USDSetAttribute Tweak Modes release gate (run 50587271009, e70f3439a0): `USDRenderMoonRayDeepTest` failed in shard 2 and passed on retry; the lane touches no MoonRay code.

- **2026-12-20 · info · refs: M500** — PR CI run 50594338145, attempt 1 (M500 - USDProject3D Lens Maps), debug build: `USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull` failed both the run and its retry (`USDRenderMoonRay_Test.cpp:3571`, worst 0.117781 > 0.01 at pixel 11,16, after "Message Dispatcher … socket was disconnected"). This is its fifth failure in two days, and the first to fail its retry as well. `NatronUtilityGoldenTest` also failed once and passed on retry. M500 does not touch deep or fog rendering.

- **2026-12-20 · info · refs: M524** — Flakes in gate run 50600183791 (M524 - Vertical Node Style), which touches no renderer code: `USDRenderMoonRayDeepTest` failed both the run and its retry; `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed once (93 s).

- **2026-12-20 · info · refs: M524** — `Tests/gui/m159_group_kinds.py` has probably failed on main since F36 made Nub the default output style (e7e7b2f19c, 2026-12-01). Its `deep_ratio` samples the straight line between the two box centres, while a Nub-style pipe now leaves from the middle of the source's bottom edge, so the edge-colour checks see 0.17, 0.08 and 0.08. M524 - Vertical Node Style fixes the script. Under local Xvfb, the same failure reproduces on a main-era build from 2026-12-17.

- **2026-12-20 · info · refs: M524** — Flakes in gate run 50607428596 (M524 - Vertical Node Style), both of which timed out once at 300 s and passed on retry: `NatronUtilityRasterPart4` (fourth time) and `Backends/NatronUtilityDeep`.
- **2026-12-20 · change-request · refs: M524** — Run the GUI bench rule for M524 - Vertical Node Style (`tools/bench/gui/run.sh --xvfb` against a fresh main AppImage, both in one sitting) on a host with Docker. The milestone shipped without it because the natron-executor-4 host has no Docker. Look for regressions in drag/move and graph redraw with many nodes, now that Edge chooses between curves and straight lines per pipe and the graph runs connector hit tests on mouse move.

- **2026-12-20 · change-request · refs: M500, M524** — `USDRenderMoonRayDeepTest` now fails its ctest retry in debug PR CI and in fast gates on unrelated branches: M500 PR CI run 50594338145, both attempts (`USDRenderMoonRay_Test.cpp:3571` coverage 0.118 > 0.01; :3526-3527 deep and flat repeat tolerance 0.0251 > 0.0231), and M524 gate 50600183791, run and retry. Its subtests compare against tolerances that MoonRay's run-to-run noise exceeds on CI runners. Make it deterministic (fixed seeds, sample counts) or set its tolerances from measured noise. This blocks clean PR CI for every branch.

### 2026-12-20T06:10:00Z — flake
- refs: M573
- M573 - USDLightMixer Node PR CI (run 50598279086, e64121bd2c) debug Test leg on a slow runner: timeouts in NatronUtilityRasterPart4, USDRenderMoonRayLooksTest, Backends/NatronUtilityAovFilm, Backends/NatronUtilityCancelLatency, Backends/NatronUtilityDeep, Backends/NatronUtilityProjection; abort-latency failures `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.44 s) and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (1.41 s). The 2048x2048 MoonRay render took 63 s (passes elsewhere in ~38 s). Rerunning the failed job.
