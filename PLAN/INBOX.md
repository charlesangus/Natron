## Pending
### 2026-12-28T14:00:00Z — change-request
- refs: M478
- New milestone, "LensFlare Biconic Surfaces", after both F13 - ZDefocus Rework and F31 - Lens Flares land. The anamorphic and cinema prescriptions from M478 - Cinema And Vintage Lens Prescriptions (on `feature/f13-zdefocus-rework`: archive grows 986 → 1084 lenses, 228 `BICONICX` surfaces) are not on main, so the F31 UAT AppImage shows no anamorphics (user noticed, 2026-12-28). LensFlare's own GPU trace (`Engine/Gpu/Kernels/lensflare_trace.slang`: sphere, CylinderX/Y, even/odd asphere shapes) and any LensFlare-specific CPU paths have no biconic/toroidal shape, so once both Features are on main LensFlare must trace biconic surfaces on CPU and GPU (reuse `Engine/Optics` and `opticsTrace.slang` from M478), its lens browser must list and preview the anamorphic lenses, thumbnails must be regenerated, and a GUI check should show an anamorphic flare (stretched ghosts/starburst). Goal: anamorphic lenses work in LensFlare.

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate40 (run for f1f36b6d12): TracedRoundGpu fails (GPU dispatch unavailable on lavapipe), NativeZDefocusGpuWideHaloTest 443 mismatches, NativeZDefocusGpu{Traced,WideHalo,WideFft,TileSkip}Test timeouts (300 s) after Phase 294.9; PhotoFilterPerf failed (likely perf flake, unrelated); LensLookupGpu passed only on retry. Own fix in progress.

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 7 (gate 52109118359 at 0d92940429): NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu now hangs past the 60 s GPU watchdog (passed in run 6 on the run-table path) since traced slices go to the GPU FFT; traced 4K benches timed out (900 s); results copy failed (scp closed), the instance was already gone. Opus fixer on FFT batching.

- **test-failure** (2026-12-27, natron-executor-3) refs: F65 — ship gate f65-ship-g2 (run 52117514523): GUI m399_viewer_number_keys segfaults (dynamic_cast during widget teardown) when the Viewer tab closes. Owner diagnosing in-lane.

- **2026-12-27 · test-failure · refs M961** — from natron-executor-6. M961 - LensFlare Ghosts For Small-Pupil Lenses gate1 (128a6a47e4): KnobLabelsTest.LabelsMatchScriptNames fails on 12 LensFlare knobs (F31 predates main's test: format knobs, light1*, usd*); ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState failed once then passed (flake, refs M916); m961_small_pupil_ghosts.py 18/19 (Kinoptik Tegea 5.7mm 12 ghost pixels vs a guessed 50 minimum; ghosts visibly present). Fixing.

- **test-failure** (2026-12-27, natron-executor-3) refs: F68 — ship gate f68-ship-g9 (run 52115076522): GeoUsdConvert.VertexNormalsWinOverPrimitiveNormalsWithAWarningNamingN — duplicate-class warning suppressed by the Feature-review change f78546a061. Owner fixing in-lane.

- **2026-12-27 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate37 (run 52109118359, 0d92940429): 1811/1811; passed only on retry: LensLookupGpu, LiveTextureUdimTest (shard 1), NativeZDefocusGpuTest (shard 2).

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate36 (run for 750f93cefb): NativeZDefocusGpuTileSkipTest timed out on both passes (stuck in TracedSkippingIsBitIdentical); LensLookupGpu and NativeZDefocusGpuTest timed out once then passed; USDRenderCyclesGeometrySettingsTest.MotionBlurOffRendersAMovingBallSharp failed once then passed (flake, refs M916). Opus fixer on the TileSkip timeout.

- **2026-12-26 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 6: `NativeZDefocusGpuTest.FourKWide22ByFftRunsOnTheGpuAndMatchesTheCpu` fell back to the CPU (fft-cap); traced GPU bench fell back on run-table-over every frame; traced CPU frame 2 381 s with no FFT slices. Opus fixer diagnosing.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 9 (run 52002010551, f24e8f3c05, release, full suite): 1763 of 1765 passed; two failed on both tries. `NativeDefocusTest.GoldenTracedLens` and `NativeZDefocusTest.GoldenTracedLens`: rounding only, at most 4.8e-07, to be re-recorded. `NativeZDefocusTest.GoldenAnamorphicLens`: 798 of 12288 values, up to 0.023, which is not rounding; being diagnosed before anything is re-recorded. The `LensTableGpu` failures of gate 4 are gone.

- **2026-12-27 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 11 (run 52042669406, 040998193b, release, lens, optics and defocus tests): 65 of 66 passed. `LensTrace.TheCacheTracesLobesOnceForEveryAngle` (LensTrace_Test.cpp:1080) failed on both tries: two tables compared bit for bit differ in values around 1e-23. New since 040998193b. Cause: the test compared a table made with the chief rays solved up front against one made without, which stop at different bits inside one tolerance; each path is identical at any thread count. The test now compares like with like exactly, and across paths within 1e-5 of the extent.

### 2026-12-27T20:00:00Z — change-request
- refs: M1096
- For natron-executor-4: add `LiveTextureUdimTest` to M1096 - Gate Flakes Round 4's sightings and move it out of its Out list, since it still flakes after M1015 - Gate Flakes Round 3. It failed once and passed on retry in M787 - Align And Distribute's gate 7 (run 52050766479) and in the F32 sync gate on 2026-12-26; also in M294 - ZDefocus Engine Revisit gate37 (run 52109118359).

### 2026-12-27T20:00:00Z — change-request
- refs: M1111
- For natron-executor-4: add this sighting to M1111 - m404 Seek GUI Stall. F35 - Pyro's Feature gate (run 52127097020, 32247b13d7): `Tests/gui/m404_geo_solver.py` "[seek] the GUI thread never stalls for 100 ms or more" failed at 145.6 ms; it passed at 70.7 ms on run 52007104960 and passed on 52048115633.

### 2026-12-27 — Tracker transform solves can overlap and race
- type: change-request
- refs: none
- Found while implementing M489 - Curve Sources From Shapes, Tracks And Cameras (P3.T3). When Tracker settings change while a transform solve is running, a second solve starts and replaces data the first solve's worker threads are still reading (`TrackerContextPrivate` solve path, Engine/TrackerContext*.cpp). M489's new export-driven re-solves wait for a running solve, but the existing settings-change trigger doesn't. Make every solve trigger serialise (or cancel and wait for) a running solve before replacing its inputs.

### 2026-12-28 — GeoPin and RenderOutput fail the node icon and geometry menu GUI checks on main
- type: change-request
- refs: none
- Seen in M489 - Curve Sources From Shapes, Tracks And Cameras' gate 11 (run 52241267115) and locally against its AppImage; both nodes come from main, not F32. `Tests/gui/node_icons_present.py`: "every native node's menu entry has an icon (iconless ['GeoPin', 'RenderOutput'])" and "[shot] the Modify submenu is open with an icon on each of its 43 nodes" (GeoPin sits in Geometry > Modify without an icon). `Tests/gui/geometry_toolbar_menu.py`: "the Geometry menu lists exactly the geometry nodes (extra ['GeoPin'])"; `Tests/gui/geometry_toolbar_submenus.py`: Modify holds an extra GeoPin. Add icons for GeoPin (F47) and RenderOutput, and add GeoPin to the two geometry menu scripts' expected lists.

### 2026-12-28 — new milestone (F32): rename curve_Wrangle to a curve kernel node
- type: change-request
- refs: none
- M1067 - Kernel Node Naming And Creation Fixes renamed every wrangle node to "kernel" on main (GeoWrangle → GeoKernel, ImageWrangle → ImageKernel, with hidden aliases for the old names). F32 - Curve Networks' `curve_Wrangle` (Engine/Nodes/Network/CurveNet/CurveNetWrangle.*) wasn't on main, so it kept the old name. Proposed milestone in F32: rename it the same way (plug-in ID, label, class/file names, docs, tests, GUI scripts, menus, hidden `wrangle` alias), following M1067's pattern. Found when main's rename broke F32's build (fixed in c70da2beab).

### 2026-12-28 — flakes: CurveNetCookSchedulerTest.FlippingExpressionFailureStands and CurveNetImageSample.ForeignDriverCookedFirst
- type: change-request
- refs: none
- Seen in M489 - Curve Sources From Shapes, Tracks And Cameras' gate 14 (run 52257498996, shard 2); both passed on retry. Tests come from M490 - Curve Sources From Images (F32 - Curve Networks).
- `Tests/Network/CurveNetCookScheduler_Test.cpp:936`: `gate->started()` was 6, expected 4 — extra cooks started while the expression flips between failing and passing (timing-dependent recook count).
- `Tests/Network/CurveNetImageSample_Test.cpp:865`: `rendersBeforeDependencies` was 1, expected 0 — an Image Sample render ran before its foreign driver had cooked.
- The second may be a real ordering race (render before its read dependency publishes), not only a test-timing issue; investigate before loosening either assertion.

### 2026-12-28 — USDCamera warns on a deliberate zero shutter
- type: change-request
- refs: none
- Found in M489 - Curve Sources From Shapes, Tracks And Cameras' `Tests/gui/curve_camera_project.py`, which sets USDCamera's Shutter to 0 so the Ray render has no motion blur. The viewer banner then shows "Shutter Close is not after Shutter Open: the camera renders without motion blur." A zero shutter set on purpose arguably shouldn't warn (only close < open should). Also note: a USDCamera that isn't read from a file always writes its 0.5-frame centred shutter, so Ray renders of moving cameras blur by default.

## Applied

### 2026-12-27 — follow-up: Export node target paths retarget on paste
- type: change-request
- refs: M1094
- In M1094 - Export Prefix Follows Renames, copy+paste and Duplicate now retarget a curve node's Export Prefix to a node pasted alongside it (user decision, `KnobHolder::onNodesPasted` -> `Follower::retargetPasted`). The curve Export node's own Targets paths (e.g. `Transform1.translate`) are still not rewritten on paste, so a pasted Export keeps driving the original. Apply the same rewrite to Export Targets (and curveNet()/Fetch Knob source paths if they behave the same), only for nodes in the paste.
- applied 2026-12-27: added as M1094.P1.T4 in M1094 - Export Prefix Follows Renames.

### 2026-12-27 — follow-up: GUI script for export prefix after a node-graph paste
- type: change-request
- refs: M1094
- Deferred from the M1094 - Export Prefix Follows Renames review (PR #868, finding 1). The node graph's own copy/paste, duplicate and clone paths now refresh read dependencies through `KnobHelper::refreshReadDependencies`, but that code lives in Gui/ (NodeGraphPrivate10.cpp, NodeGraph40.cpp, NodeGraph45.cpp) and no gtest can drive it; the gtest covers only the script graph-op replay. Add a Tests/gui script: copy a curve network together with its export target, paste it, rename the pasted target, and check the pasted network's Export Prefix follows and drives the pasted node (also for Duplicate and Clone).
- applied 2026-12-27: added as M1094.P1.T3 in M1094 - Export Prefix Follows Renames.
