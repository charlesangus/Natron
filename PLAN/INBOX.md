## Pending

- **2026-12-26 · test-failure · refs M653** — from natron-executor-2. M653 - Pipe Label Placement gate2 (run 51972684410, 49ef85378f): ctest 1753/1753; m653_pipe_labels 10 failed (A2/Mask unconnected labels report no text pixels; Vertical connected labels missing at zoom 0.5; script wrongly expected no A2), pipe_grab 1 failed (dot-ring pipe colour sampled #646464 instead of white). Fixing locally.
- **2026-12-26 · test-failure · refs M1077** — from natron-executor-2. M1077 - Node Shape System + M1076 - Anchor UAT Round 1 Fixes combined gate (run 51976554573, ff16932b1a): ctest 1717/1717; 22/26 GUI pass (all anchor scripts). Failing: m1077_node_shapes (Dot pipe end, empty body rect), m80_raw (backdrop title "DevelopRAW" vs "Develop RAW"), node_style_prefs (new pref inside a checked group), graph_connector_goldens (switch_inspector, dot_chain, kind_polymorphic: intended shape changes). Fixing locally.
- **2026-12-26 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate35 (run 51972197416, c3fc8cc311): LensLookupGpu, NativeZDefocusGpuTracedTest and NativeZDefocusGpuTileSkipTest each hit the 300 s ctest timeout once and passed on retry (lavapipe under ctest -j load); 1811/1811. LensLookupGpu has timed out in gates 32-35; these suites may need longer timeouts before PR CI's slower debug build.
- **2026-12-26 · flake · refs M916** — from natron-executor-6. M1067 - Kernel Node Naming And Creation Fixes gate4 (run 51952625623, ebf6dd2c85): `Backends/NatronUtilityCancelTest` passed only on retry; 1750/1750 otherwise.

- **2026-12-26 · test-failure · refs M1076** — from natron-executor-2. M1076 - Anchor UAT Round 1 Fixes gate2 (run 51940622496, a5e53ffcfc): ctest 1716/1716 green; GUI: m902_anchor_navigation 7 failed (Tab-menu Find lists nothing), f53_rename_anchor setup script error, and f53_anchor_backdrop_colour, f53_anchor_shortcuts, f53_hide_inputs_dot, f53_label_dot_anchor, f53_locked_link_input timed out (exit 124). New scripts and Tab-menu port from this milestone; fixing locally against the gate AppImage.
- **2026-12-26 · test-failure · refs F46** — from natron-executor-1. F46 - UV Editor gate 7 (run 51943781381, `c66570674a`): ctest `Viewer3DNavigationPresetTest.DefaultKeyBindingsAreUnambiguous` failed (rerun too; likely the new Tear Off shortcut). GUI: `m735_uv_view.py` 168/3 (checker brightness checks vs the new labelled grid; 'the USD scene is drawn'), `f46_uv_seams.py` 304/3 (Sew side pick; Quick Selection off pick/clear), `m736_uv_edit.py` 149/1 (Tear Off Shift drag carries 16 of 25 shared vertices). Being fixed in F46.
- **2026-12-26 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 5 (RTX 3060, gate34 51917421198 build): 4K GPU gtests didn't start (`libopenvino.so.2650` missing in the dev image container); thin-lens branch benches rendered but the bench parser crashed on the new `gpu-batch` stats lines; traced CPU frame 2 took 633 s (FFT chosen for only 2 of 38 used slices); traced GPU fell back on the 58.6 GB run-table estimate and timed out. Opus fixer diagnosing.
- **2026-12-26 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate34 (run 51917421198, ac702f27d6): 1811/1811 after retries; passed only on retry: LensLookupGpu, NativeZDefocusGpuWideFftTest (shard 1), NativeZDefocusGpuTest (shard 2). WideFft and LensLookupGpu retried in gate33 too.

- **2026-12-26 · test-failure · refs M956** — from natron-executor-2. M956 - Kernel Signature Help And Hover Docs gate2 (run 51877207605, c3faa7a182): `Sites/KernelCompletionTable.Completes/4` (`@|`) failed: candidate 4 was `name`, expected `P`, after built-ins were added to `@` completion. Fixed on the lane.
- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate32 (run in cat-pm-M294-gate32.log, ebbe27fee2): `NativeZDefocusGpuWideHaloTest` still hangs (60 s GPU watchdog, then 300 s ctest timeout, both passes) after the test was shrunk 2.5x — likely a real hang in the >256 px halo path. `LensLookupGpu` and `NativeZDefocusGpuTracedTest` timed out once each and passed on retry (113 s and 60 s). Being diagnosed on the lane.
- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 3 (run 51834533432, `41197482f7`): `m736_uv_edit.py` 101 passed, 1 failed: "[Tool's UV Attribute] feed GeoUVEdit both uv attributes" (a section first reached after the gate 2 script fix). ctest 1716/1716; other GUI scripts green.
- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 2 (run 51806776485, `2ee5523f7e`, after the review fixes): `GeoUVPicker.IslandsReadTheAttributeThePickerResolved` failed at Tests/GeoUVView_Test.cpp:594 (pickIsland returned { 0 }, expected { 0, 1 }), deterministic on rerun; `m736_uv_edit.py` failed 1 of 92: "[Panel open, view not fed] view GeoUVProject, upstream of GeoUVEdit". Both are new checks from the review fixes; sent to a fixer.
- **2026-12-25 · test-failure · refs M1037** — from natron-executor-3. M1037 - Edit Mode Pie Menu gate 2 (a1eaf9388e, run in .local/tmp/pm-queue/logs/m1037-g2.log): m1037_edit_mode_pie 7 FAIL (Transform mode-on stays on while pie up; ColorCorrect Shadows/Midtones/Highlights wedges missing, ring/click picks); m119_trackball_layout 1 FAIL (CrosshairReveal HUD at (257,258) for a real move to (400,300)) — passed on M1035 g3, likely the hold tracker's event filter. Being fixed in the lane.
- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate31 (run 51816804335, 10f537fb50): `NativeZDefocusGpuWideHaloTest.TracedWideHaloRunsOnTheGpuAndMatchesTheCpu` hit the 300 s ctest timeout on both passes (lavapipe); all other 1747 tests passed, including NativeZDefocusGpuTest and the GPU traced/FFT suites. Being diagnosed on the lane.
- **2026-12-25 · test-failure · refs F53** — from natron-executor-2. The F53 - Anchors And Links ship gate1 never started: build.sh refuses a detached HEAD, and the ship worktree was detached. The fix was to check out the Feature branch, and it was redispatched as gate2 (run 51808897797). It was a process slip, not a code failure.
- **2026-12-25 · flake · refs M1015** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` failed (Tests/OverlayPointMap_Test.cpp:1286, `released.expired()` false) and passed on retry.
- **2026-12-25 · test-failure · refs F34** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `CardProject25DTest.ALiveLensMapRendersAsItsFileDoes` and `NativeLensDistortionSceneMapTest.ALiveMapWarpsAsItsFileDoes` abort on `Node::purgeAllInstancesCaches` main-thread assert (Engine/Node.cpp:8359), also on retry. Caused by the Feature; being fixed on the F34 branch.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 10 (run 51683754827, be6b6175d5): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 again (skipped frames [1, 6, 11, 19]; mean frame 49.7 ms vs 46 ms budget on CI llvmpipe). Same checks as gate 6 and the main baseline; software-GL timing.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M959 - RenderScheduler Concurrent Test Latch PR #804 CI (run 51655152006, dd1db2e8a0), debug leg: `USDTexturePaintPrepareTest` (timeout 300 s) and `USDTexturePaintTest` (timeout 600 s) timed out on a slow runner (total test time 7731 s) and passed on retry; the PR only touches Tests/RenderSchedulerConcurrent_Test.cpp.
- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 6 (run 51640958217, edb3a01b54): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 (skipped frames; mean frame 51.8 ms vs 46 ms budget on CI llvmpipe). Same two checks failed on the main baseline gate (52.0 ms); timing on software GL, not code.
### 2026-12-24 — test-failure: M294 4K GPU dispatch hang on RTX 3060
- type: test-failure
- refs: M294
- from: natron-executor-6

Cloud VM run (RTX 3060 12 GB, driver 580.95): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` aborted with "the GPU dispatch did not finish within 60000 ms" on the 3840x2160 window, and the branch bench never finished a 4K frame in 900 s. Being fixed on the M294 branch.

### 2026-12-26 — test-failure: M1067 gate1 GUI failures
- **test-failure** (refs: M1067) — Remote gate run 51877447423 (M1067 - Kernel Node Naming And Creation Fixes, gate1). ctest 1720/1720. GUI: kernel_graph_auto_connect.py 10/11 ("GeoKernelGraph created with nothing selected: the Tab menu opens" FAIL); kernel_search_aliases.py 74/75 ("tab menu: particlevop: the Tab menu opens" FAIL) — both right after a Tab-created kernel graph; m404_geo_solver.py 151/153 ([seek] kept frame 3 within 1 s; GUI stall 131.3 ms — known base regression, see M873 entry). Fixer dispatched for the Tab-menu failures.

### 2026-12-26 — test-failure: M1067 gate2 GUI failures
- **test-failure** (refs: M1067) — GUI regate run 51905488667 (M1067 - Kernel Node Naming And Creation Fixes, 36c3572310): kernel_graph_auto_connect.py 33/35 — "[GeoKernelGraph created with nothing selected] input 0 is free (it holds GeoPrimitive1)" and the same for ParticleKernelGraph (GeoPrimitive2). kernel_search_aliases.py 88/88. Fixer diagnosing whether the builders connect to a stale selection.

### 2026-12-26 — test-failure: M294 gate33 retried flakes
- **test-failure** (refs: M294) — Remote gate run 51903437228 (M294 - ZDefocus Engine Revisit, 4a9a1e8b84): 1749/1749 after retries. Passed only on retry: RenderIsolation and LensLookupGpu (shard 1), NativeZDefocusGpuWideFftTest (shard 2). NativeZDefocusGpuWideHaloTest passed first time after the per-axis FFT block fix.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Anamorphic Chief Ray Search On The GPU gate (run 51898358900, 81cffcc736, release): 1760 of 1762 passed; two failed and failed again on the retry. `LensTableGpu.TheChiefRaySearchReachesTheImageCirclesEdgeAlongX` asks for a lens with no stated focal length (a mistake in the new test). `NativeZDefocusTest.GoldenAnamorphicLens` differs in 78 of 12288 values by at most 1.2e-07, the expected rounding-level change. Both are being fixed on the lane: corrected test inputs, re-recorded golden.

### 2026-12-25 — test-failure: M294 VM run 3 (4K abort batching, traced timeout)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 3 (RTX 3060, 19 cores, gate25 build ef6674a90f; .local/vast/runs/cloud-gpu-20261225T044936Z): `NativeZDefocusGpuTest.FourKWide22AbortStopsBeforeTheNextSlice` failed at NativeZDefocusGpu_Test.cpp:1238 (largestBatchWork 20300083200 vs bound 268435456: a command buffer held a whole gather). FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu passed in 35 s (was a 60 s hang). 4K traced-lens bench timed out at 900 s with no frame on both GPU and CPU. Thin-lens 4K: branch GPU 4.2 s vs main 7.1 s, CPU 7.2 s vs 11.9 s.

### 2026-12-25 — test-failure: M294 VM run 4 (FourK GPU hang, traced 4K)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 4 (RTX 5060 Ti 16 GB, 19 cores, gate26 build cad9fa3022; .local/vast/runs/cloud-gpu-20261225T071124Z): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` hung ("the GPU dispatch hung", core dumped); it passed in 35 s on the RTX 3060 in run 3 before the composite column split. 4K traced bench: GPU falls back at once (run-table estimate 42 GB vs 3.2 GB limit); CPU gather took ~790 s wall for 11 slices and was cancelled at 900 s (max 48k runs per kernel). Thin 4K: branch GPU 1.9 s vs main 3.5 s, CPU 10.7 s vs 23.9 s.

### 2026-12-25 — test-failure: M294 gate29 GPU traced failures, LiveTextureUdim retry

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate29 (run 51784154992, 857e8c7d10, lavapipe): LensLookupGpu 10 GPU traced-kernel build tests fail (TracedKernels, PetzvalColour, FieldGrid, Shaped, FrontFilter, ApertureTexture, SpotMesh, SpotMeshFootprint, CharacterZero, UnmarkedTracedKernelsAreLeftAlone); NativeZDefocusGpuTest AnAbortWhileTheTracedKernelsBuildStopsTheBuild, ApertureMapMatchesTheCpu, FrontFilterImageMatchesTheCpu, TracedDoubleGaussMatchesTheCpu, TracedPupilPhaseAtADepthStepMatchesTheCpu; NativeZDefocusGpuTileSkipTest.UploadedDepthSkippingIsBitIdentical. Under diagnosis. Also LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile passed only on retry.

### 2026-12-25 — test-failure: M294 gate30 NativeZDefocusGpuTest timeout

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate30 (run 51799773298, aa33caad2f, lavapipe): ctest 1745/1746. NativeZDefocusGpuTest hit the 300 s ctest timeout, then failed on rerun (first build with the GPU FFT gather). LensLookupGpu, failing at gate29, now passes. Under diagnosis.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 3 (run 51949523440, 58eabcab9f, release, lens, optics and defocus tests only): 66 of 67 passed. `NativeZDefocusTest.GoldenAnamorphicLens` failed on both tries with the same 78 values and 1.2e-07 as in run 51898358900. Expected; its golden is recorded again at the end of the milestone.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 4 (run 51978464967, e9cf47085c, release, lens, optics and defocus tests only): 72 of 75 passed; three failed on both tries. `LensTableGpu` (`EveryClassicDesignMatchesTheCpuBake`, `AnamorphicFieldGridMatchesTheCpuBake`, `PupilTermsMatchTheCpuBake`): the old double device grid against the new single-precision CPU grid, a comparison later commits replace; gate 8 (run 51999114571) has to confirm it. `NativeDefocusTest.GoldenTracedLens`, `NativeZDefocusTest.GoldenTracedLens` and `.GoldenAnamorphicLens`: rounding only, at most 3.6e-07 in the values read; to be re-recorded once the lens-table work is final.

- **2026-12-26 · flake · refs M906** — from natron-executor-8. M896 - Pyro Redesign Audit, Proof And UAT PR #838 CI (run 51974895008, df01cf2b3d): `GeoDisplayMarkersTest` passed only on retry; M896 does not touch it.
## Applied

### 2026-12-26 — test-failure: M490 gate 1 cook-dependency tests; ParticleSolverGpuGraphTest flake
- type: change-request
- refs: M490
- M490 - Curve Sources From Images gate 1 (run 51971128165, Phase 1 at f93838fec7): `CurveNetCookSchedulerTest.CookDependencyEditRecooksDependent` (dependent's hash unchanged after a dependency edit, then 60 s timeout) and `.SingleThreadPoolNoDeadlock` (60 s timeout on a 1-thread pool) failed; opus fixer on it. `ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState` failed once and passed on retry (unrelated flake).
- applied 2026-12-26: both M490 failures were the test node not folding its cook dependencies into its hash; fixed in 3a1e6e813b (contract documented in CurveNetCookable.h), verified by gate 2. The ParticleSolverGpuGraphTest flake is unrelated to M490.

### 2026-12-26 — change-request: usd_editprim_relationships.py expects the old light level
- refs: F38
- from: /cat-plan (split from natron-executor-6's "Storm viewport about 4x dimmer" entry)
- The dimmer viewport is intended. M664 - Delegate Light Unit Parity (#663, 2026-12-18) scales a normalized sphere light by 1/4 in Storm to match UsdLux, and the script lights its cube with exactly that light. On F38 - Scene Authoring And Lighting's branch, raise `LIGHT_EXPOSURE` in `Tests/gui/usd_editprim_relationships.py` from 5.0 to 7.0 (two stops, the factor of 4) and keep `MIN_LIT_LEVEL`. Confirm it on the Feature's ship gate.
- applied: natron-executor-1, 2026-12-26 — queued for F38 right after the main sync lands (d643813254); confirmed on the F38 ship gate.

### 2026-12-26 — follow-up: Fetch may miss cycles through curveNet() reads
- type: change-request
- refs: M490
- Found in M490 - Curve Sources From Images' freshness check, unconfirmed: `CurveNetFetch::CycleSearch` (`CurveNetFetch.cpp:152-350` on F32 c790f734ad) does not follow curveNet() reads (`KnobHelper::getCurveNetReads`). A Fetch whose path knob's expression reads the same network, set before the Fetch path, may form a cycle that isn't refused. M490.P2.T4 moves the search into `CurveNetDependencySearch` and adds the reads for Image Sample behind a flag; decide whether Fetch should use them too, with a test.
- applied 2026-12-26: folded into M490.P2.T4 (the shared search follows curveNet() reads for Fetch too, with a test).
