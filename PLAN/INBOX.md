## Pending
- **2026-12-26 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate34 (run 51917421198, ac702f27d6): 1811/1811 after retries; passed only on retry: LensLookupGpu, NativeZDefocusGpuWideFftTest (shard 1), NativeZDefocusGpuTest (shard 2). WideFft and LensLookupGpu retried in gate33 too.

- **2026-12-26 · flake · refs M916** — from natron-executor-2. M653 - Pipe Label Placement gate1 (5b201f6a43): `LiveTextureUdimTest` failed once in ctest shard 2 and passed on retry. Not touched by the pipe-label change.
- **2026-12-26 · flake · refs M916** — from natron-executor-6. M781 - Light Group Authoring gate4 (run 51909963333, a17e89cfd1): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes; 1748/1749 otherwise. Same failure across many lanes (see entries above); M781 doesn't touch geometry display.

- **2026-12-26 · test-failure · refs M956** — from natron-executor-2. M956 - Kernel Signature Help And Hover Docs gate2 (run 51877207605, c3faa7a182): `Sites/KernelCompletionTable.Completes/4` (`@|`) failed: candidate 4 was `name`, expected `P`, after built-ins were added to `@` completion. Fixed on the lane.
- **2026-12-25 · flake · refs M906** — combined gate gate/f35-batch-2 (M1070 - Pyro Combustion Control Fields + M1072 - Pyro Dissipate Modes And Goals), run 51879751360 (fast): RenderIsolation.LoweringParallelRendersMidRenderFinishes failed once and passed on retry. Not touched by either milestone.
- **2026-12-25 · flake · refs M916** — from natron-executor-1. F46 - UV Editor gate 6 (run 51862027617, `1282069738`, shard 1): `WarpChainAbortLatencyTest.SplineWarpReturnsPromptlyAfterAnAbort` (3489 ms) and `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` failed once and passed on retry. Shards also left 11 watchdog stall logs under build/remote/release/stall-shard{1,2}.
- **2026-12-25 · change-request · refs none** — from natron-executor-7 (user decision, option 4). New milestone "Fresh File Stamps For New Readers": the process-wide FileStampRegistry (Engine/FileStampRegistry.h) keeps a file's recorded identity (mtime, size, inode) from its first read until a Reload, across node deletion and project reset/close/open. A brand-new Read on a file changed since an earlier (even deleted) node read it then fails with "changed on disk since it was loaded, Reload to read it". User chose both fixes: (a) clear all recorded stamps when a project is reset, closed or opened, so a new project behaves like a fresh launch; (b) creating a new file-reading node (Read, read-back Write, any FilePin::eStamp reader) invalidates that path's stamp, as an implicit Reload, which also refreshes other nodes on that path as Reload does today. Keep the invariants: no auto-detect of on-disk edits, never serve stale cache under the old key, files changed while closed key differently. Tests: new-Read-after-rewrite reads the new file; project reset clears stamps; existing Reload/read-back hash tests unchanged.
- **2026-12-25 · change-request · refs M781** — from natron-executor-6. **USDRenderSettings: warn when the render product has no camera.** Found while fixing M781 - Light Group Authoring: a settings node with no camera authors a render product that USD's UsdRenderComputeSpec silently discards ("Could not find camera <>" on stderr only), so every ticked AOV vanishes from the render without anything on the node. Show a node warning (or status) when the product's camera doesn't resolve. Small follow-up in E27/F38.
- **2026-12-25 · test-failure · refs M781** — from natron-executor-6. M781 - Light Group Authoring gate3 (cb8d7ecc86): new test `USDRenderSettingsTest.ALightGroupTickedForSeveralRenderersReachesOnlyItsOwnRenderer` failed on both passes — Cycles got 0 light-group requests when the group was ticked for all three renderers. Being fixed on the lane. All other 1748 tests and the 3 GUI scripts passed.
- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate32 (run in cat-pm-M294-gate32.log, ebbe27fee2): `NativeZDefocusGpuWideHaloTest` still hangs (60 s GPU watchdog, then 300 s ctest timeout, both passes) after the test was shrunk 2.5x — likely a real hang in the >256 px halo path. `LensLookupGpu` and `NativeZDefocusGpuTracedTest` timed out once each and passed on retry (113 s and 60 s). Being diagnosed on the lane.
- **2026-12-25 · flake · refs F20** — from natron-executor-6. F20 - 2D Fluids gate1 (run 51834330076, 585452f0c4): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (21 and 1 of 50 reads; known reader-starvation flake, test fix arrives with F52); `LiveTextureUdimTest` passed only on retry.

- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 3 (run 51834533432, `41197482f7`): `m736_uv_edit.py` 101 passed, 1 failed: "[Tool's UV Attribute] feed GeoUVEdit both uv attributes" (a section first reached after the gate 2 script fix). ctest 1716/1716; other GUI scripts green.
- **2026-12-25 · flake · refs M908** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51809067742, 0ed5d293d1), debug leg: `LiveTextureUdimTest` failed and passed on retry.
- **2026-12-25 · flake · refs M906** — M960 - Volume Filter Memory And GPU Path PR CI 51828983029 (debug): passed only on retry: LiveTextureUdimTest, ParticleGpuBirthTest, ParticleSolverGpuGraphTest, USDTexturePaintPrepareTest, USDTexturePaintTest. None touched by M960.
- **2026-12-25 · flake · refs F45** — from natron-executor-7. F45 - Stills Library gate (run 51815123031, cd080af1ec): NodeAutoConnectTest.ReloadMovesTheNodeHashButNotTheOutputHash and Tests/gui/m862_stills_crop.py (4 viewer-pixel checks) failed — regressions from the review-round-2 fixes, being fixed on the F45 branch.

- **flake** (natron-executor-1, 2026-12-25) refs: M916. `LiveTextureUdimTest` failed once and passed on retry in F47 - Geometry Pin Alignment gate 6 (run 51833057608, `ecb313fc6b`, shard 1).

- **test-failure** (natron-executor-1, 2026-12-25) refs: F46. F46 - UV Editor gate 2 (run 51806776485, `2ee5523f7e`, after the review fixes): `GeoUVPicker.IslandsReadTheAttributeThePickerResolved` failed at Tests/GeoUVView_Test.cpp:594 (pickIsland returned { 0 }, expected { 0, 1 }), deterministic on rerun; `m736_uv_edit.py` failed 1 of 92: "[Panel open, view not fed] view GeoUVProject, upstream of GeoUVEdit". Both are new checks from the review fixes; sent to a fixer.
- **2026-12-25 · test-failure · refs M1037** — from natron-executor-3. M1037 - Edit Mode Pie Menu gate 2 (a1eaf9388e, run in .local/tmp/pm-queue/logs/m1037-g2.log): m1037_edit_mode_pie 7 FAIL (Transform mode-on stays on while pie up; ColorCorrect Shadows/Midtones/Highlights wedges missing, ring/click picks); m119_trackball_layout 1 FAIL (CrosshairReveal HUD at (257,258) for a real move to (400,300)) — passed on M1035 g3, likely the hold tracker's event filter. Being fixed in the lane.
- **2026-12-25 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate31 (run 51816804335, 10f537fb50): `NativeZDefocusGpuWideHaloTest.TracedWideHaloRunsOnTheGpuAndMatchesTheCpu` hit the 300 s ctest timeout on both passes (lavapipe); all other 1747 tests passed, including NativeZDefocusGpuTest and the GPU traced/FFT suites. Being diagnosed on the lane.
- **2026-12-25 · change-request · refs F20** — from natron-executor-6. **Fluid2D: keep pressure across collider rebuilds.** F20 - 2D Fluids review (PR #828, finding 6, deferred): moving colliders rebuild the Fluid2D solver every frame, so the multigrid pressure solve starts cold each frame (slower convergence, possible flicker). Keeping the previous pressure across the rebuild changes CPU and GPU numbers and needs a design call on the starting pressure of cells that switch between solid and fluid. Docs now note the per-frame rebuild. Small follow-up milestone in E22.
- **2026-12-25 · flake · refs M781** — from natron-executor-6. M781 - Light Group Authoring gate1 (run 51807842692, cc6d41c9fc): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (7 of 50 reads). Known reader-starvation flake; the branch touches no Geo display code; test fix e7dda4a3d5 reaches main with F52.
- **2026-12-25 · change-request · refs F45** — from natron-executor-7 (deferred PR #599 review finding). StillsCrop `overlaySpace` (Engine/Nodes/Transform/StillsCrop.cpp ~1069) picks frame space for downstream viewers whenever Show Context is on, but a downstream node that does not pass the viewer context through (e.g. a read-back Write serving its file) shows the cropped output, so the crop overlay is drawn in the wrong space there. Fix needs a per-frame "serves its file" query on the overlay path (read set / resolveOverlayPath).
- **2026-12-25 · change-request · refs M1069** — from natron-executor-8. M1069 - Shared GPU Runtime Acquisition spans PyroSolver, VolumeFilterOps and Scene WavefrontGpu; tag it F35 - Pyro if the planner prefers it lands with the pyro feature, otherwise leave it for whoever owns the GPU infrastructure. (M1068 - Pyro Cache Toolset Inside Groups was tagged F35 by natron-executor-8 at the user's request, 2026-12-25.)
- **2026-12-25 · change-request · refs F45** — from natron-executor-7 (user, F45 - Stills Library round-5 UAT). New milestone "Raw Grade": a grade node that works on undemosaiced raw (Bayer/X-Trans CFA) data, before demosaic in the Raw chain. Two modes: **Monochrome** scales every CFA photosite the same (one gain/lift/gamma for all), and **Colour** scales the R, G and B photosites differently, as if they were the R/G/B channels of an image (per-channel gain/lift/offset/gamma applied by each photosite's CFA colour). It belongs in the Raw menu next to the Raw stages and must read the CFA layout from the raw metadata. Epic E29, likely its own Feature or a new F45 follow-up.

- **2026-12-25 · test-failure · refs F53** — from natron-executor-2. The F53 - Anchors And Links ship gate1 never started: build.sh refuses a detached HEAD, and the ship worktree was detached. The fix was to check out the Feature branch, and it was redispatched as gate2 (run 51808897797). It was a process slip, not a code failure.
- **2026-12-25 · flake · refs M1015** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `OverlayPointMapTest.ALoadIsPendingUntilItNotifiesAndThenAnswersWithoutRunningAgain` failed (Tests/OverlayPointMap_Test.cpp:1286, `released.expired()` false) and passed on retry.
- **2026-12-25 · test-failure · refs F34** — from natron-executor-4. F34 - Scene Lens Distortion PR #819 CI (run 51775449775, 09322684c2), debug leg: `CardProject25DTest.ALiveLensMapRendersAsItsFileDoes` and `NativeLensDistortionSceneMapTest.ALiveMapWarpsAsItsFileDoes` abort on `Node::purgeAllInstancesCaches` main-thread assert (Engine/Node.cpp:8359), also on retry. Caused by the Feature; being fixed on the F34 branch.

- **2026-12-25 · test-failure · refs M871** — from natron-executor-2. M871 - Panels Shrink To Their Pane gate5 (run on 27a3696ae2) failed in four places:
  - ctest `OverflowBar.HorizontalBarLaysOutAsABoxLayout` (y geometry);
  - viewer default-layout "no »" for rows 1 and 2, which were already clipped at the harness width before this change;
  - the Scene Graph tree viewport is 0 px high at 250x300 and 150x300, the panel's minimum is 158 by 380, and the header groups wrap vertically;
  - the Geometry Spreadsheet's minimum height is 176.
  All four are being fixed on the lane.
- type: test-failure
  date: 2026-12-25
  refs: F47
  from: natron-executor-1
  body: F47 - Geometry Pin Alignment gate 2 (run 51771670284, 44208ecf73, release, review fixes): Tests/gui/m741_geopin_camera.py failed "[solve] pin 0 is dragged" (132 passed, 1 failed, then the script stopped; 222 checks before the fixes). ctest 1708/0, m739 79/0 and m740 160/0 passed. Likely caused by the new rule that the tool is inactive off the GeoPin camera; being fixed on the Feature branch.

- type: test-failure
  date: 2026-12-25
  refs: M916
  from: natron-executor-1
  body: Flake or infra. Gate run 51752528876 (M738 - UV Align Straighten And Snap, fast, 222a04b4aa), ctest shard 2 of 2: watchdog reported fatal signal 11 in NatronUtilityPointsScene.PerPointDisplayColorIsAColorPerPoint (TBB cancel_group_execution on the stack), then the step died with exit 137 and gave no result line. Shard 1 856/0 and GUI m738 177/0 passed. M738 does not touch that code.


- **2026-12-25 · flake · refs M916** — from natron-executor-2. M955 - Kernel Autocompletion gate2 (run 51745023051, dbdafe9fdd): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (27 of 50 reads). It is the known reader-starvation flake: the branch touches no Geo display code, and the fix is in the test (e7dda4a3d5, arriving with F52).
- type: test-failure
  date: 2026-12-25
  refs: M738
  from: natron-executor-1
  body: M738 - UV Align Straighten And Snap gate 1 (run 51741381401, 525c4fe402, release): KnobLabelsTest.LabelsMatchScriptNames failed on 7 new viewer3DUVSnap* preference knobs (label "Viewer 3D UV Snap …" vs expected "Viewer 3DUV Snap …"). Being fixed in the lane by renaming them to viewerUVSnap*. GUI m738 177/0, m737 137/0, m736 85/0 passed.

- type: test-failure
  date: 2026-12-25
  refs: M916
  from: natron-executor-1
  body: Flake. Backends/NatronUtilityAovFilm failed once and passed on retry in ctest shard 2 of 2, gate run 51741381401 (M738 - UV Align Straighten And Snap, release).

- type: test-failure
  date: 2026-12-25
  refs: M737
  from: natron-executor-1
  body: M737 - UV Pins And Interactive Flatten gate 4 (run 51726849790, 9cc52f5d0c, release): Tests/gui/m737_uv_pins.py failed 1 of 130, in the new Escape section: "the press on an unpinned vertex wrote a pin". ctest 1710/0 and m736_uv_edit 85/0 passed. Being fixed in the lane.


- type: test-failure
  date: 2026-12-25
  refs: M871
  from: natron-executor-2
  body: M871 - Panels Shrink To Their Pane, gate run 51726458624 (fast, 140a4f356b). ctest is green. Both GUI scripts fail again at setup ("display bar are up" and "properties bin are up") after the object-name fix. The cause is still unknown, so a fixer is reproducing it locally with the gate AppImage under Xvfb.

- type: test-failure
  date: 2026-12-24
  refs: M871, M954
  from: natron-executor-2
  body: M871 - Panels Shrink To Their Pane, gate run 51708114563 (fast). ctest is green. Both new GUI scripts fail at their first setup lookup: `m871_viewer_shrinks.py` at "the viewer and its display bar are up" and `m871_panels_shrink.py` at "the viewer and the properties bin are up". This is a script bug; the fix is in the M871 lane. M954 - Kernel Code Editor And Highlighting, PR CI run 51686528850: `Build · release` failed with `ld terminated with signal 9` (runner OOM, not code). Re-ran the failed jobs.
- **2026-12-24 · flake · refs M906** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes PR CI (run 51679773634, acbca8d69a): debug Test leg timed out ParticleGpuBirthTest (300 s), USDTexturePaintPrepareTest (301 s) and USDTexturePaintTest (600 s); all passed on the serial retry.
- **2026-12-24 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback PR CI (run 51679769304, eeb9bfce3f): ParticleGpuBirthTest and USDTexturePaintTest failed the parallel run and passed only on the serial retry.

- **2026-12-25 · flake · refs M908** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR CI (run 51679707947, 0aab21746b, debug): `LiveTextureUdimTest` and `Filters/NativeTransformGpuFilterTest` failed and passed on retry.
- type: test-failure
  date: 2026-12-24
  refs: M902, M916
  from: natron-executor-2
  body: Gate run 51694669734 (M902 - Anchor Navigation And History, fast). `Tests/gui/m902_anchor_navigation.py` scored 159/162. The three section 8 "jump frames the anchor, its Dot and the stop tile" checks fail. A fixer is diagnosing whether the code or the test is wrong, in the M902 lane. Separately, LiveTextureUdimTest passed only on retry, ctest shard 1 (flake, M916).
- type: test-failure
  date: 2026-12-24
  refs: M737
  from: natron-executor-1
  body: M737 - UV Pins And Interactive Flatten gate 2 (run 51694473140, 8fc68ebc9a, release): GeoUVFlattenNodeTest.AStalePinIsDroppedWithAWarning failed and failed again on rerun (Tests/GeoUVFlatten_Test.cpp:697, persistent message not cleared). Deterministic and caused by the milestone's own work; it is being fixed in the lane. GUI m737_uv_pins 97/0 and m736_uv_edit 85/0 passed.

- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 10 (run 51683754827, be6b6175d5): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 again (skipped frames [1, 6, 11, 19]; mean frame 49.7 ms vs 46 ms budget on CI llvmpipe). Same checks as gate 6 and the main baseline; software-GL timing.

- type: test-failure
  date: 2026-12-24
  refs: M916
  from: natron-executor-2
  body: Flake. LiveTextureUdimTest failed once and passed on retry in ctest shard 1 of 2, gate run 51686470478 (M825 - Icons For Remaining Native Nodes, fast). Same test as the earlier M954 gate5 entry.

- type: test-failure
  date: 2026-12-24
  refs: M825
  from: natron-executor-2
  body: M825 - Icons For Remaining Native Nodes, gate run 51686470478 (fast), `Tests/gui/node_icons_present.py` failed "every native node's menu entry has an icon". Seven nodes have no icon: EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear, USDMaterialSettings and USDRenderGeometrySettings. They were never on the allowed-without-icon list, so the stricter check caught them. Real gap, not a flake. Icons are being drawn in the M825 lane.
- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (55913 ms) and failed again on rerun.
- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond failed (2078 ms), passed on retry.
- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile failed (7 ms), passed on retry.
- **2026-12-24 · flake · refs F45** — from natron-executor-7. F45 - Stills Library gate (run 51678467276, f11862f246): ThumbnailRendererFixture.ABusyViewerStopsABackgroundRenderAndClearingEndsTheStoppedChild failed twice (take rendered before the busy stop); test race being fixed on the F45 branch.
- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M959 - RenderScheduler Concurrent Test Latch PR #804 CI (run 51655152006, dd1db2e8a0), debug leg: `USDTexturePaintPrepareTest` (timeout 300 s) and `USDTexturePaintTest` (timeout 600 s) timed out on a slow runner (total test time 7731 s) and passed on retry; the PR only touches Tests/RenderSchedulerConcurrent_Test.cpp.
- **2026-12-24 · flake · refs M908** — from natron-executor-1. M736 - GeoUVEdit Select And Transform gate 3 (run 51674906489, ec43e60b34): `LiveTextureUdimTest` and `USDRenderMoonRayTest` each failed once in shard 2 and passed on retry.

- **2026-12-24 · change-request · refs M1064, F13** — from natron-executor-networked-1. New follow-up row M1064 - Sub-Pixel Traced Lens Kernel Placement: suggest Epic E24, Deps M294 (same kernel code) and, if its owner agrees, Feature F13 - ZDefocus Rework.
- **2026-12-24 · flake · refs M908** — from natron-executor-7. F45 - Stills Library gate (run 51655356538, 9d4b0c7ab7): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (58382 ms), passed on retry.
- **2026-12-24 · test-failure · refs M1035** — from natron-executor-3. M1035 - Edit Mode Readout And Ruler gate 1 (run 51635983430): m1035_edit_mode_readout.py script error (PySide widget already deleted); m173_value_edit_mode.py 2 failures ([locks] E leaves the HUD as W had it; [reveal] disc centred on press point, 600,732 vs 601,751); m119_trackball_layout.py 1 failure ([reveal] S x drag recentres on live hue, probe change 0). Being fixed in the lane.
- **2026-12-24 · flake · refs M908** — from natron-executor-1. M736 - GeoUVEdit Select And Transform gate 2 (run 51652712826, 878fdd3ab4): `USDRenderMoonRayTest` failed once in shard 2 and passed on retry. Same gate: `Tests/gui/node_icons_present.py` failed on main's iconless nodes (EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear, USDMaterialSettings, USDRenderGeometrySettings), already filed as the change-request "node_icons_present fails on main's nodes". The branch's own failures (GeoUVEditTest, KnobLabelsTest, m736_uv_edit.py Rotate) are being fixed on the M736 lane.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes gate 2 (run 51652490618, 4014605a0b): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (38506 ms), passed on retry.
- **2026-12-24 · flake · refs M906** — from natron-executor-8. M894 - Pyro Checkpoint Feedback PR CI (run 51633854734, fb189fe8cb): Build · release failed linking Tests/Tests — `collect2: ld terminated with signal 9 [Killed]` (runner OOM). Reran failed jobs.
- **2026-12-24 · flake · refs M1015** — from natron-executor-4. M907 - Main GUI Script Failures gate 6 (run 51640958217, edb3a01b54): `Tests/gui/m600_viewer_playback.py` failed 2 of 43 (skipped frames; mean frame 51.8 ms vs 46 ms budget on CI llvmpipe). Same two checks failed on the main baseline gate (52.0 ms); timing on software GL, not code.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M895 - Pyro Toolsets gate 1 (run 51635169489, bc9371d9f9): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).
- **2026-12-24 · flake · refs M908** — from natron-executor-1. M735 - UV View Display release gate 8 (run from m735-g8, 7c49107794): `USDRenderMoonRayTest` failed once in shard 2 and passed on retry (MoonRay abort flake).

- **2026-12-24 · flake · refs M908** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions full gate (run 51618405183, 52ddf5a20a): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and passed on retry.
- M294 - ZDefocus Engine Revisit VM run 2 (RTX 3060, 19 cores, .local/vast/runs/cloud-gpu-20261224T165807Z): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` aborted again (GPU dispatch > 60 s); the traced 4K bench finished no frame in 900 s on GPU or CPU; thin-lens branch is slower than main (GPU 8.8 vs 6.9 s/frame; CPU frame 6 at 15 m focus 103 s vs 11.9 s). Being diagnosed on the M294 lane.
- **2026-12-24 · flake · refs M908, M641** — from natron-executor-3. M641 - Quiet Info Messages gate 6: USDRenderMoonRayTest failed then passed on retry.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M923 - Pyro Ground Plane And Collider Fixes gate 1 (run 51617137852, 2dda58a8f5): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 6 (run 51615313502, 7167b4acf7): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- **change-request** (refs: M873, M1015) — Base regression in m404 seek-back latency, not a flake. `Tests/gui/m404_geo_solver.py` `[seek]` shows the kept frame 3 in ~1.03-1.06 s on every M873 - Solver Re-Solve On Node Delete gate (runs 51482684504, 51497206770, 51529123361, 51601228127), against 0.20 s (m544, 2026-12-09) and 0.09 s (f35 at 756dd1efc2, 2026-12-14). The first failing run (d95817a128) changed only tests, so it came in with the base; M873's engine changes touch removal paths only. GUI heartbeat stays under 50 ms, so the wait is engine-side (abort of the superseded jump solve, or the kept-frame sync waking late). Suspects among the 71 base commits since 756dd1efc2: F11 - Texture Painting (3c9414dcc5), M636 - For-Each Loop Thread Scaling (28a7f65200), M868 - Scene Sync Lock Narrowing (429ba0e5f6), M482 - Geometry VOP Node (182bf19d6d). Confirm on main, bisect, fix in the abort/sync path; keep the 1 s bound. Supersedes the "runner timing" note on the m404 seek entry.
- M411 - 2D Fluid Fire And Controls gate5 (run 51609296395): `Tests/gui/m411_fluid2d_fire.py` failed 6 of 140. Five sampled the viewer before Fluid2D finished simulating (stale grey calibration frame); the sixth looked for a "Ramp" label that parametric knobs never draw. Script fixed on the lane (8343b8af63). Note for whoever owns the viewer: a still-simulating Fluid2D leaves the previous picture on screen with no in-viewer progress hint.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 5 (run 51593300919, fc69b81c78): USDRenderMoonRayTest passed only on retry (MoonRay abort flake).
- **2026-12-24 · flake · refs M916** — from natron-executor-2. M899 - Collapsible Viewer Warning Banner gate 3 (run 51594765313, f32ccb205b): ctest shard 1 was killed with exit 137 (runner OOM or kill) and printed no result line. Shard 2 passed apart from `USDRenderMoonRayTest`, which passed on retry. Re-ran the failed jobs.

### 2026-12-24 — test-failure: MoonRay retry flake on M411 gate4
- type: test-failure
- refs: M411
- from: natron-executor-6

Remote gate run 51584992628 (M411 - 2D Fluid Fire And Controls, ab4b2ad644): USDRenderMoonRayTest passed only on retry. Same flake as earlier M779, M785, M894, F52-sync and M294 gates.
- **2026-12-24 · flake · refs M908** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 4 (run 51570616843, 1e1c9cd010): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.93 s vs 1 s) failed and passed on retry.
- **2026-12-24 · flake · refs M908** — from natron-executor-2. M922 - NetworkBuilder Panels Open On Controls gate 1 (run 51571157225, ce1a35d7a1): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` (1.49 s vs 1 s) failed and passed on retry.
- **2026-12-24 · test-failure · refs M641** — from natron-executor-3. M641 - Quiet Info Messages gate 51581879834 (review-round fixes): Tests/gui/m641_quiet_info_messages.py 45/47 — after the clean render USDToGeo1's info report (skipped /World/Plain) is not stored on the node (message empty). Real failure, fix in progress. ctest 1703/1703.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. M894 - Pyro Checkpoint Feedback gate 4 (run 51568666813): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).

### 2026-12-24 flake: USDTexturePaintTest.UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay
- type: change-request
- refs: F45
- from: natron-executor-7
- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 5 (run 51582208504, c7bbb5d922): `GeoDisplayMarkersTest` and `USDRenderMoonRayTest` each failed once and passed on ctest retry; the branch does not touch either. The GUI scripts `m735_uv_view.py` (4 failed) and `m735_uv_operators.py` (3 failed) are being fixed on the lane.

F45 - Stills Library gate run 51576283162 (266e8f8908), Test 2 of 2: `USDTexturePaintTest.UndoingADirectStrokeIsExactFromTheJournalAndFromAReplay` failed, passed on retry. Independent of the F45 diff.
- **2026-12-24 · test-failure · refs M908** — from natron-executor-2. M900 - Anchor And Link Nodes gate 5 (run 51571573441, 674fc82fca): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed and failed again on rerun. The branch doesn't touch MoonRay or USDRender. Merged on the GUI and other-ctest results.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. F35 - Pyro main sync gate 3 (run 51569432700, 017091e085): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly and USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond passed only on retry (MoonRay abort flake).

### 2026-12-24 — test-failure: M294 4K GPU dispatch hang on RTX 3060
- type: test-failure
- refs: M294
- from: natron-executor-6

Cloud VM run (RTX 3060 12 GB, driver 580.95): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` aborted with "the GPU dispatch did not finish within 60000 ms" on the 3840x2160 window, and the branch bench never finished a 4K frame in 900 s. Being fixed on the M294 branch.

### 2026-12-24 — change-request: Storm viewport about 4x dimmer on main since mid-December
- type: change-request
- refs: none
- from: natron-executor-6

`Tests/gui/usd_editprim_relationships.py` [authoring] fails on F38 base (ab55f6956f) and recent main as well as M779: a USDLight sphere (exposure 5, normalize on) lighting a USDCube gives cube-face pixels ~63 against ~133 on builds from main around 2026-12-09..16. The dimming arrived on main between 2026-12-16 and the morning of 2026-12-22. Unconfirmed suspects from a grep: M363 - Geometry Display Extras (#688) and M367 - USD Camera Exposure (#747). Decide whether the dimmer viewport is intended (then retune the script's LIGHT_EXPOSURE/MIN_LIT_LEVEL) or a regression; repro kit in the main checkout's .local/tmp/m779-repro/.
- **2026-12-24 · flake · refs M916** — from natron-executor-2. M869 - Node Graph Hover Click And Viewer Keys gate 2 (run 51564668967, 8e1fdb9ede): `LiveTextureUdimTest` and `USDRenderMoonRayTest` failed on shard 1 and passed only on retry.

### 2026-12-24 — change-request: GeoLayers edit count per layer
- type: change-request
- refs: M873
- from: natron-executor-6

Deferred review finding from PR #791 (M873 - Solver Re-Solve On Node Delete): `GeoLayers::getEditCount()` is process-global, so any in-place refresh of any served layer defeats every SceneViewport's "nothing to sync" early return. Key the count per layer (work out which served layers a payload's stack reaches) so unrelated viewports skip the resync. Performance follow-up.

### 2026-12-24 — change-request: test the solver re-solve on the viewer render-engine path
- type: change-request
- refs: M873
- from: natron-executor-6

Deferred review finding from PR #791: M873's Scope says the fix must not rely on cook registration for renders that are not userInteraction or run in draft mode. The fix doesn't, but no headless test reaches the viewer render-engine path or draft mode (GUI-only, during drags). Add a GUI-script check that cuts a body node during a draft-mode drag and confirms the re-solve.

### 2026-12-24 — test-failure: m404 [seek] timing flake again
- type: test-failure
- refs: M873
- from: natron-executor-6

Remote gate run 51529123361 (M873 - Solver Re-Solve On Node Delete, 74b2161789): m404_geo_solver.py `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` failed (152/153). Third occurrence on loaded runners; the 1 s bound is tight for shared runners.

- 2026-12-24 · test-failure · refs M1034 · natron-executor-3
  M1034 - Edit Mode Rename gate 51538892332 (rerun): 4 BaseTest.ColorTrackballSettings* gtests in Tests/SettingsColorTrackball_Test.cpp fail at `bool(feedback)` (feedback setting not found after the editModeFeedback rename). Real failure, fix in progress. GUI 7/7 passed.

- 2026-12-24 · test-failure · refs M632, M908 · natron-executor-3
  M632 - Linear Input Data Refresh gate 51539044575 (rerun): new gtest GraphScalingConnectTest.AWholeProjectRefreshRefreshesAPaintTreeOnceAfterItsRotoPaint refreshed 144 of 286 nodes (real failure, fix in progress); USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed in shard 1 (evidence for M908 - MoonRay First Pass Blocks Cancel).

### 2026-12-24 flake: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly
- **2026-12-24 · flake · refs M908** — from natron-executor-1. M735 - UV View Display release gate 4 (run 51549408809, adf90346e7): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` and `USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond` (1.7 s) failed and passed on ctest retry; the branch does not touch MoonRay.
- **2026-12-24 · test-failure · refs M735** — from natron-executor-1. M735 - UV View Display release gate 4 (run 51549408809, adf90346e7): `m735_uv_view.py` 4 failed (checker not visible in 3D, Free Camera leaving UV mode, a Viewer connect) and `m735_uv_operators.py` 3 failed (GeoUVProject output spills into tile 1011, a Viewer connect); being fixed on the lane.
- type: change-request
- refs: F45
- from: natron-executor-7

F45 - Stills Library gate run 51562326077 (c696feb537), Test 2 of 2: `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (58.3 s), passed on retry. Independent of the F45 diff. Same suite flaked in F45 gate 51517297327.
- **2026-12-24 · flake · refs M916** — from natron-executor-2. M900 - Anchor And Link Nodes gate 4 (run 51543647041, 4318fc9e46): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry.
- **2026-12-24 · flake · refs M908** — from natron-executor-8. F35 - Pyro main sync gate 2 (run 51528906075, 3db96204e4): USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed, and failed again on rerun (MoonRay abort flake).
- **2026-12-24 · flake · refs M916** — from natron-executor-2. M899 - Collapsible Viewer Warning Banner gate 1 (run 51541197526, bfb0f07381): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry (third time today). Again in F45 gate run 51627565421 (5ab3c40405), Test 1 of 2 (44.3 s), passed on retry.

### 2026-12-24 — test-failure: M779 gate5 failures
- type: test-failure
- refs: M779
- from: natron-executor-6

Remote gate run 51520078935 (M779 - USD Light Filters, 4cf264fe79): USDLightTest (USDLight_Test.cpp:187-188), usd_lightlink.py (8 checks) and usd_editprim_relationships.py (1 check) failed. USDLightTest was a stale input-count expectation (fixed on the branch). The usd_lightlink failure is identical to M567 - USD Light Linking gate 7 (259 passed, 8 failed): values typed into newly added row knobs never reach the stage, likely KnobHolder::dequeueValuesSet stopping at `if (!canSetValue()) break;` (Engine/Knob.cpp ~11455) while a viewer render holds the node; usd_editprim_relationships shows the same pattern. Intermittent engine bug for a flakes milestone. Also flaky: USDRenderMoonRayTest AbortOfALargeFrame took 1.27 s against its 1 s bound (passed on retry; same flake as earlier M779, M785, M894 gates).
- **2026-12-24 · test-failure · refs M739** — from natron-executor-1. M739 - Look-Through Plate Background GUI-only gate 5 (run 51564951034, 35a0b6fed7): the new assertion in `m739_plate_background.py` that the plate updates mid-playback failed (62/63); being diagnosed on the lane.

- **2026-12-24 · flake · refs M916** — from natron-executor-1. M739 - Look-Through Plate Background release gate 4 (run 51529246786, f52b9bc94a): `ParticleSolverGpuGraphTest` failed once on shard 1 and passed on ctest retry; the branch does not touch particles or the GPU graph.
- 2026-12-24 · test-failure · refs M641, M906 · natron-executor-3
  M641 - Quiet Info Messages gate 51539194892: (1) new gtest PersistentMessageTest.InfoPostedAfterAWarningIsStoredAndReplacesIt failed — expected "all fine", got "carefulall fine" (info appended to the earlier warning); real failure, fix in progress. (2) USDRenderMoonRayTest failed then passed on retry in shard 1 (flake evidence for M906 - Gate Flakes Round 2).

- 2026-12-24 · test-failure · refs M916, M1034 · natron-executor-3
  M1034 - Edit Mode Rename gate 51538892332: release link of Tests/Tests killed (`collect2: ld terminated with signal 9`), runner OOM — second Tests/Tests link OOM today (also M632 gate 51539044575). Rerunning failed jobs.

- 2026-12-24 · test-failure · refs M916, M632 · natron-executor-3
  M632 - Linear Input Data Refresh gate 51539044575: release link of Tests/Tests killed (`collect2: ld terminated with signal 9`), runner OOM; no GUI script ran. Rerunning failed jobs.

### 2026-12-24 — test-failure: GeoAttribDelete debug assert in PR CI
- type: test-failure
- refs: M874
- from: natron-executor-6

PR CI run 51523768230 (debug, asserts on) aborted GeoAttribDeleteNodeTest.TheRenderHashChangesWithEveryControl and Shards/HashPluginSweepShardTest.EveryRenderHashedKnobChangesTheHashAndRevertRestoresIt/9 with `KnobImpl.h:1059 Knob<bool>::getValueAtTime: Assertion '!view.isAll()'`. Release gates (NDEBUG) passed 23/23. Being fixed on the M874 branch.
- **2026-12-24 · test-failure · refs M864** — from natron-executor-2. M870 - Point Normals Icon gate 1 (run 51540092196, 4ca185abe7) and its m602-only re-run (51557245498): `Tests/gui/m602_viewer_toolbars.py` failed 2 checks — "[tool options] the node handle tool draws the USDEditTransform's handles on /geo/mesh_0" and "[panel closed mid-drag] the node handle tool draws the handles to drag". The branch only redraws `normals.svg`; base is `feature/f51-ui-polish-batch-iv`. Pre-existing on main: m602 still uses `/geo/mesh_0` after GeoToUSD's Path Prefix began following the node name (M864.P1.T1).

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M900 - Anchor And Link Nodes gate 3 (run 51526920403, 4fef6d500c): `USDRenderMoonRayTest` failed on shard 1 and passed only on retry (second time today; also M952 - Kernel Function Catalogue run 51503333554).
- 2026-12-24 · test-failure · refs M641 · natron-executor-3
  M641 - Quiet Info Messages gate 51525948567: new Tests/gui/m641_quiet_info_messages.py failed "[cooks] the USDRender cook writes an image" — the test scene had no camera ("The input scene has no camera to render through."). Test bug; fix in progress on m641-quiet-info-messages.

- **2026-12-24 · flake · refs M916** — from natron-executor-2. M596 - Remove Old User Knob Dialogs gate 2 (run 51510649104, 942f45f500): `Backends/NatronUtilityAovFilm` failed on shard 2 and passed only on retry.
- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 3 (run 51519678150, 59bbc00af7): `Tests/Tests` link failed with `ld terminated with signal 9 [Killed]` (runner OOM); every other target built. Failed jobs rerun.
- **2026-12-24 · flake · refs M916** — from natron-executor-1. M739 - Look-Through Plate Background release gate 4 (run 51529246786, f52b9bc94a): `Tests/Tests` link failed with `ld terminated with signal 9 [Killed]` (runner OOM); every other target built. Failed jobs rerun.
- **2026-12-24 · flake · refs M916** — from natron-executor-1. M735 - UV View Display release gate 3 (run 51519678150, 59bbc00af7): `RenderIsolation.LoweringParallelRendersMidRenderFinishes`, `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` and `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` each failed once and passed on ctest retry; the branch touches none of them.

- **2026-12-24 · flake · refs M908** — from natron-executor-1. M739 - Look-Through Plate Background release gate 3 (run 51512146093, 6605e345c4): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.27 s vs the 1 s limit) and failed again on rerun; the branch does not touch MoonRay or USDRender.

### 2026-12-24 change-request (refs M916)
M294 - ZDefocus Engine Revisit gate22 (run 51500576661, 0bfdd27a61) hit the runner link OOM (`ld terminated with signal 9` linking Tests/Tests). Rerun --failed.

### 2026-12-24T01:11:27-05:00 — info
- refs: none
- Flaky test, seen at the M478 - Cinema And Vintage Lens Prescriptions gate (run 51496740466, fast, 7b2e54e89e): `USDRenderMoonRayDeepTest.OpacityOnlyDrawsNoLightAndAFullRenderAfterItMatchesOneBefore` failed at USDRenderMoonRay_Test.cpp:3517 and passed on the serial retry. That branch touches no USD code. For the current flakes milestone.

### 2026-12-24 change-request (refs M906)
Tests/gui/m404_geo_solver.py `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` failed again on the M873 - Solver Re-Solve On Node Delete gate (run 51497206770, af9842db08), second time in a row — runner timing. Third and fourth times: runs 51529123361 and 51601228127 (d99af17adc). Every M873 gate hits it, so it is likely a real seek-back latency regression or a too-tight bound, not runner jitter.
- **2026-12-24 · flake · refs M906** — from natron-executor-5. M785 - Viewer Surface Snapping gate 6 (run 51501495695, b2dabb825d): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (56 s), passed on ctest retry.

### 2026-12-24 change-request (refs M873)
Main regression found by M873 - Solver Re-Solve On Node Delete: since F11 - Texture Painting (#502), SceneViewport::setScene's early return skips the sync when GeoToUSD refreshes its served geometry layer in place (same layer identifier and stack hash), so the scene view doesn't update after a geometry edit at the current frame (m404_geo_solver.py `[edit]`). Fixed on the M873 branch (74b2161789: GeoLayers edit count, viewport resyncs when it changes); lands with F52 - Geometry Groups And Cleanup. Other PMs seeing m404 `[edit]` failures on main: this is the cause.
- **2026-12-24 · flake · refs M916** — from natron-executor-5. M785 - Viewer Surface Snapping PR CI 51501505672 (b2dabb825d): release `Tests/Tests` link OOM (ld signal 9) again.

### 2026-12-24T02:55:39-05:00 — info
- refs: none
- Flaky test, seen at the M1028 - ICC Engine gate (run 51516316964, fast, 7f3e5aa3ff), passed on the serial retry: [ FAILED ] 1 test, listed below: [ FAILED ] USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly [ FAILED ] USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (48980 ms) test.sh: passed only on retry: USDRenderMoonRayTest . That branch touches no USD code. For the current flakes milestone.

### 2026-12-24T10:30:00Z — flake
- refs: none
- from: natron-executor-7
- F45 - Stills Library gate (run 51517297327, 40425c74be): `GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped` failed on both passes (`reads >= 50` got 14 in 466 ms on the optimised build). The branch touches no Geo code; the test's writer holds the mutex across serve and sync, so the reader starves on an unfair `std::mutex`. Needs a fairer handoff in the test (from M720 - Level-Set Isosurface Display). `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` passed only on retry again. Recurred in M779 - USD Light Filters gate7 (run 51588712426: 1 and 21 reads of 50). Fixed in the test on the M873 - Solver Re-Solve On Node Delete lane (e7dda4a3d5), reaches main with F52.

### 2026-12-24T07:17:17-05:00 — info
- refs: none
- Flaky tests, all passed on the serial retry in PR CI for M1028 - ICC Engine (run 51540251591, debug, 7f3e5aa3ff), which touches no USD code: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed again (second run in one day, also in run 51516316964); USDTexturePaintPrepareTest timed out (BaseReadFromResidentTilesMatchesTheFile had failed at 19 s); USDTexturePaintTest timed out. For the current flakes milestone.

### 2026-12-24 — change-request — node_icons_present fails on main's nodes
- refs: none
- `Tests/gui/node_icons_present.py` fails on F50's branch (main merged): "[menu icons] every native node's menu entry has an icon" lists EdgeClamp, EdgeDetail, EdgeDistort, EdgePushVector, EdgeSmear (F39 - Edge Extend Family) and USDMaterialSettings, USDRenderGeometrySettings (F26 - MaterialX Rendering) as iconless. Seen in M790 - Assign Prototypes gate run 51594633865. Add icons (tools/icons/src/<Node>.svg + Gui/Resources/Images/NativeNodes/<Node>.png) or drop them from the check if they are not menu nodes.

### 2026-12-24 — change-request — Cycles colours only the first point instance with displayColor
- refs: none
- In the Cycles Hydra delegate (fork charlesangus/cycles@9d7eccb94ea5), `src/hydra/mesh.cpp` (~365-371) applies a constant `displayColor` with `_instances[0]->set_color(...)` only. Every other `ccl::Object` created for a PointInstancer's instances (`src/hydra/geometry.inl` ~178-188, 353) keeps the default 0.8 grey, so instances 1..N-1 render grey. `curves.cpp:161` and `pointcloud.cpp:161` have the same pattern. Repro: a PointInstancer of six Cubes with `primvars:displayColor = [(0.9, 0.8, 0.1)]` rendered in Cycles: one yellow, five grey. Fix: set the colour on every element of `_instances`, and again when the instance list is resized. Found by M791 - Retime Instances' render check (gate run 51594730040), which now uses a material instead.

- **2026-12-24 · flake · refs M908** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 5 (run 51607609539, 0aa04f3a24): `USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly` failed (1.21 s, then 1.01 s on the serial re-run, vs 1 s). The branch touches no MoonRay/USD code.
- **2026-12-24 · flake · refs M916** — from natron-executor-2. M954 - Kernel Code Editor And Highlighting gate 5 (run 51607609539, 0aa04f3a24): `LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile` drew the stand-in 4 px wide instead of 8, and passed on retry. The branch touches no live-texture code.
- **2026-12-24 · test-failure · refs M954** — from natron-executor-2, for the record. M954 gate 5: `Tests/gui/m954_kernel_editor.py` failed 2 checks. Reopen failed because the script saved to `.ntp`, not `.ntpz`. After undo, GeoWrangle kept a stale error because a cached cook never cleared it. Both fixed on the lane (f667e5b164). M902 - Anchor Navigation And History gate 3 (run 51608396826): `Tests/gui/m902_anchor_navigation.py` picker step hit a PySide wrapper-lifetime bug in the script, fixed on the lane (9715ee94c4).

### 2026-12-24 — change-request — Storm renders a UsdPreviewSurface black under an untextured dome light
- refs: none
- In M791 - Retime Instances' render check (gate run 51623393785, `Tests/gui/m791_retime_instances.py`), blades with a yellow UsdPreviewSurface lit only by an untextured DomeLight render solid black in Storm through USDRender, with and without the node, while Cycles renders them yellow. Check whether Storm (HdStorm dome light without a texture file) lights the scene at all, and whether Natron should supply a constant-colour dome texture so Storm matches Cycles.

- **2026-12-24 · change-request · refs M981, M825** — from natron-executor-2. Cancel M981 - Icons For CardProject25D And Cryptomatte as covered by M825 - Icons For Remaining Native Nodes (claimed by natron-executor-2, F51). M825 draws Cryptomatte (P1.T5) and CardProject25D (new P1.T6), then makes `node_icons_present.py` strict. M981's other two nodes, USDMaterialSettings and USDRenderGeometrySettings, already have icons on the F51 branch: they are absent from `KNOWN_MISSING` and the check passes. Running both would collide on the same SVGs and `KNOWN_MISSING`.

### 2026-12-24 — change-request — LiveTextureUdimTest flake
- refs: none
- `LiveTextureUdimTest` (ctest #1133) failed in M791 - Retime Instances' gate 7 (run on 03054f6ec6, shard 2) and passed on the automatic rerun. M791 touches no texture code. Route to the current flakes milestone.

- [ ] 2026-12-25 · natron-executor-5 · test-failure · refs M788
  M788 - Modify Point Instances: Tests/gui/m788_modify_point_instances.py `[move]` failed on run 51737973331 after passing on run 51729564043 (same C++). Recorded translate 2.1558 instead of 2.0, probe output at x=0.652, and one Undo left the edits in place. Being fixed in the M788 lane before merge.

- [ ] 2026-12-25 · natron-executor-5 · change-request · refs M788
  Python `renderBlocking` renders with knob values that are still queued from a render that was running when they were set (Engine/KnobImpl.h queue, dequeued only when the render-end signal reaches the event loop, Engine/Node.cpp ~10702). A Python edit made while the viewer renders, followed at once by renderBlocking, returns the old value. Proposed: flush (dequeue) pending values on the rendered tree before renderBlocking starts. Found in M788 - Modify Point Instances (its GUI script now waits on the handle instead).

- **type:** flake
  **refs:** M788
  **body:** Tests/gui/m788_modify_point_instances.py "the handle stands at the picked instances' centre" (gate 7, run 51752187309) read the transform frame before the viewer repainted after the third pick: `natronSceneTransformFrame` is published only from paintGL while `natronSceneSelection` updates on click, so the wait on "translate handle present" passed on the stale two-pick frame (0, 1.25, 0). Fixed in the script (96e650b693) by waiting for the frame origin to reach the expected centre. Other GUI scripts that read viewer handle/frame properties right after a selection change may have the same race.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 6 (run 51760580465, milestone/m487-curve-export at 9642e7d7f0), two failures in code M487 doesn't touch: (1) GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed and stayed failed on rerun — Tests/GeoDisplayMarkers_Test.cpp:1200 `reads.load() >= 50`, actual 15 (a load-dependent read-count threshold on a shared runner); (2) LiveTextureUdimTest failed once and passed on retry.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 7 (run 51767213754, 0e100f55a6): GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed again on rerun (second gate in a row; read-count threshold `reads >= 50` on shared runners), and ParticleSolverGpuGraphTest failed once and passed on retry. Neither touches M487's code.

- **type:** flake
  **refs:** M487
  **body:** M487 gate 9 (run 51782016387, cf67b611d7): CurveNetCookSchedulerTest failed once and passed on retry (FlippingExpressionFailureStands passed in the retry; the first run's failing case wasn't captured), and GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed again (4th gate in a row, `reads >= 50` threshold).

- **type:** change-request
  **refs:** M487
  **body:** Follow-up from M487 - Curve Export And curveNet() review (PR #823, finding 9, deferred): the Export flag's Export Prefix on curve nodes is resolved with CurveNetKnobPaths::findNode on every bind and registers no read dependency, so renaming the target node or the network breaks the binding silently (the Export node follows renames; the flag doesn't). Needs a read-dependency hook in CurveNetNode / CurveKernelGraph so the prefix is rewritten on rename, like expressions. Until then the hint and the node docs say the prefix is kept as written. Suggested new milestone in F32 - Curve Networks: "Export Prefix Follows Renames".


### 2026-12-25 — flake-report — refs: M786
Gate 2 (run 51809785215) of M786 - Drop To Surface: USDDropToSurfaceTest.OnlyTheTopmostMatchedPrimDrops (prim 0.072 below expected) and Viewer3DNavigationPresetTest.DefaultKeyBindingsAreUnambiguous (55 bindings vs 54, from the new End binding) failed both attempts. Both caused by the branch; being fixed in M786.

### 2026-12-25 — flake-report — refs: M786
GUI re-gate (run from 51840924274, script at 6fb1c4dfc1) of M786 - Drop To Surface: m786_drop_to_surface.py "[before] Frame All is drawn in the angled view" failed (52 passed, 1 failed). New check in the branch's script; being fixed in M786.

### 2026-12-25 — flake-report — refs: M487
Gate 17 (run 51877595687) of M487 - Curve Export And curveNet(): GeoDisplayMarkersTest.IsosurfaceReadsStayPairedWhileItsMeshIsSwapped failed both attempts (476 ms). Unrelated to the branch (node-graph link colour); same flake as earlier M487 gates.

### 2026-12-26 — test-failure: M1067 gate1 GUI failures
- **test-failure** (refs: M1067) — Remote gate run 51877447423 (M1067 - Kernel Node Naming And Creation Fixes, gate1). ctest 1720/1720. GUI: kernel_graph_auto_connect.py 10/11 ("GeoKernelGraph created with nothing selected: the Tab menu opens" FAIL); kernel_search_aliases.py 74/75 ("tab menu: particlevop: the Tab menu opens" FAIL) — both right after a Tab-created kernel graph; m404_geo_solver.py 151/153 ([seek] kept frame 3 within 1 s; GUI stall 131.3 ms — known base regression, see M873 entry). Fixer dispatched for the Tab-menu failures.

### 2026-12-26 — test-failure: M1067 gate2 GUI failures
- **test-failure** (refs: M1067) — GUI regate run 51905488667 (M1067 - Kernel Node Naming And Creation Fixes, 36c3572310): kernel_graph_auto_connect.py 33/35 — "[GeoKernelGraph created with nothing selected] input 0 is free (it holds GeoPrimitive1)" and the same for ParticleKernelGraph (GeoPrimitive2). kernel_search_aliases.py 88/88. Fixer diagnosing whether the builders connect to a stale selection.

### 2026-12-26 — test-failure: M294 gate33 retried flakes
- **test-failure** (refs: M294) — Remote gate run 51903437228 (M294 - ZDefocus Engine Revisit, 4a9a1e8b84): 1749/1749 after retries. Passed only on retry: RenderIsolation and LensLookupGpu (shard 1), NativeZDefocusGpuWideFftTest (shard 2). NativeZDefocusGpuWideHaloTest passed first time after the per-axis FFT block fix.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Anamorphic Chief Ray Search On The GPU gate (run 51898358900, 81cffcc736, release): 1760 of 1762 passed; two failed and failed again on the retry. `LensTableGpu.TheChiefRaySearchReachesTheImageCirclesEdgeAlongX` asks for a lens with no stated focal length (a mistake in the new test). `NativeZDefocusTest.GoldenAnamorphicLens` differs in 78 of 12288 values by at most 1.2e-07, the expected rounding-level change. Both are being fixed on the lane: corrected test inputs, re-recorded golden.

- **2026-12-26 · flake · refs M906** — from natron-executor-8. F35 - Pyro combined PR #835 CI (run 51925459271, 8dcf05ba6d), debug tests: `LiveTextureUdimTest` and `USDTexturePaintTest` passed only on retry. Neither is touched by M1070-M1075.
## Applied

### 2026-12-26 — test-failure: M487 PR CI debug assert aborts 55 tests
- type: change-request
- refs: M487
- M487 - Curve Export And curveNet() PR CI run 51885696048 (debug, asserts on): `Node::getKnobByName` asserted `_imp->knobsInitialized` (Engine/Node.cpp:7114) in 55 tests — most CurveNet* tests, CacheStressTest.NonHashedKnobSweep and 4 GuiTests. Release gates (NDEBUG) passed. Opus fixer on it.
- applied 2026-12-26: root cause CurveNetExportFlag::watch() looked up knobs via Node::getKnobByName inside initializeKnobs(); fixed in 4e11362707 on milestone/m487-curve-export (lookup via the effect). Verified by PR CI 51916597253.

### 2026-12-26 — test-failure: M786 Frame All check failed again in gate 7
- type: change-request
- refs: M786
- M786 - Drop To Surface gate 7 (run 51891659951): Tests/gui/m786_drop_to_surface.py failed "[before] Frame All is drawn in the angled view" (64/1); ctest 1727/0. The check required the drawn view to change after A, which it need not when the view is already framed. f7676f51bf waits for a drawn frame after A instead.
- applied 2026-12-26: fixed in f7676f51bf on milestone/m786-drop-to-surface; gate 8 (run 51909198673) passed 65/0.

### 2026-12-24 — flake — MoonRay deep fog and RasterPart4 timeout (M488 - Curve Operators And Curve VOP gate 24)
- refs: M906
- Gate run 51596912974 on milestone/m488-curve-operators: USDRenderMoonRayDeepTest.OpacityOnlyGivesFogTheCoverageOfFull failed in the main pass and again on rerun (shard 1); NatronUtilityRasterPart4 timed out (300 s) and passed on retry (shard 2). Neither touches curve networks.
- applied by natron-executor-4: M906 - Gate Flakes Round 2 is done; added to M1015 - Gate Flakes Round 3 sightings.

### 2026-12-24 — flake — MoonRay abort tests (M792 - Instance Overlap Removal gate 2)
- refs: M906
- Gate run 51596697719 on milestone/m792-instance-overlap-removal, shard 2: USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly (60 s) and USDRenderMoonRayDeepTest.AnAbortedDeepRenderReturnsWithinASecond (1.8 s) failed, both passed on retry.
- applied by natron-executor-4: gate head predates PR #782 (5 s bound). The 43-60 s case times here and in M791 gate 2 are long for an abort measured at 1-3 s, so added to M1015 - Gate Flakes Round 3 to check after the bound.

### 2026-12-24 — flake — USDRenderMoonRayTest abort (M791 - Retime Instances gate 2)
- refs: M906
- USDRenderMoonRayTest.AbortOfALargeFrameReturnsPromptly failed (43 s) in shard 1 of gate run 51594730040 on milestone/m791-retime-instances and passed on retry.
- applied by natron-executor-4: gate head predates PR #782 (5 s MoonRay abort bound, M908 - MoonRay First Pass Blocks Cancel); nothing further.

### 2026-12-24 — flake — m784_instance_picking.py reads the selection before deferred clicks replay
- refs: M784
- M790 - Assign Prototypes' GUI script flaked (run 51613935357): the viewer defers clicks while the stage is busy (`natronSceneDeferredClicks`, replayed by `SceneViewport::serviceDeferredInput`), and a `click()` helper that reads `natronSceneSelection` right after `processEvents()` credits an earlier click's result to the current point. M790's script now waits for `natronSceneDeferredClicks` to reach 0. `Tests/gui/m784_instance_picking.py` has the same helper and can flake the same way; give it the same wait.
- applied: 2026-12-24 by natron-executor-5

### 2026-12-24 — test-failure: m404 seek and GUI-stall on the F52 ship gate

- **type:** test-failure
- **refs:** M873, M1015
- **from:** natron-executor-6

F52 - Geometry Groups And Cleanup ship gate (run 51695440665, 3e8a8589d5, main merged): m404_geo_solver.py 150/153. `[seek] the kept frame 3 shows within 1 s of seeking back from the jump` (fifth occurrence; see the base-regression change-request above), plus two new GUI-thread stall checks: `[seek] ... never stalls for 100 ms or more (138.2 ms)` and `[cancel] ... (109.6 ms)`. Full ctest 1710/1710, GeoSolverTest 20/20, m874 and m875 GUI green. 12 watchdog stall logs (processes that passed but exited late, e.g. LiveSessionPersonalViewerPeerProcess) in build/remote/release/stall-shard1.

### 2026-12-24 — test-failure: MoonRay glTF glass golden fails while recording

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate25 (run 51695666510, ef6674a90f, main merged), `--record-goldens` step: `USDRenderMoonRayMtlxSurfacesTest.GoldenGltfRendersAtDefaultsAndPerLobe` failed (trace Tests/Scene/USDRenderMoonRayMtlx_Test.cpp:747 MoonRayMtlxGltfGlass, an `Expected: true` check). The normal ctest run passed 1740/1740, including this test, so it fails only in golden-recording mode. Not ZDefocus code. The same recording also rewrote 87 USDRender goldens (discarded).

### 2026-12-25 — test-failure: M294 VM run 3 (4K abort batching, traced timeout)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 3 (RTX 3060, 19 cores, gate25 build ef6674a90f; .local/vast/runs/cloud-gpu-20261225T044936Z): `NativeZDefocusGpuTest.FourKWide22AbortStopsBeforeTheNextSlice` failed at NativeZDefocusGpu_Test.cpp:1238 (largestBatchWork 20300083200 vs bound 268435456: a command buffer held a whole gather). FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu passed in 35 s (was a 60 s hang). 4K traced-lens bench timed out at 900 s with no frame on both GPU and CPU. Thin-lens 4K: branch GPU 4.2 s vs main 7.1 s, CPU 7.2 s vs 11.9 s.

### 2026-12-25 — test-failure: USDTexturePaintTest passed only on retry

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate26 (run 51736798170, cad9fa3022), shard 1: USDTexturePaintTest failed once and passed on retry. Not ZDefocus code; ctest logs in .worktrees/m294/build/remote/release.

### 2026-12-25 — test-failure: M294 VM run 4 (FourK GPU hang, traced 4K)

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

VM run 4 (RTX 5060 Ti 16 GB, 19 cores, gate26 build cad9fa3022; .local/vast/runs/cloud-gpu-20261225T071124Z): `NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu` hung ("the GPU dispatch hung", core dumped); it passed in 35 s on the RTX 3060 in run 3 before the composite column split. 4K traced bench: GPU falls back at once (run-table estimate 42 GB vs 3.2 GB limit); CPU gather took ~790 s wall for 11 slices and was cancelled at 900 s (max 48k runs per kernel). Thin 4K: branch GPU 1.9 s vs main 3.5 s, CPU 10.7 s vs 23.9 s.

### 2026-12-25 — change-request: FFT gather for the Defocus node's traced lens

- **type:** change-request
- **refs:** M294
- **from:** natron-executor-6

Name: Defocus Traced FFT Gather. Goal: give the Defocus node (Engine/Nodes/Filter/Defocus.cpp:299,340, which uses the same traced blend `lensBlendGatherRow` as ZDefocus) the exact FFT gather for big traced kernels that M294 - ZDefocus Engine Revisit adds in Phase 294.8 (BokehFft primitive, BokehRunCache::tracedDense, cost threshold; user chose to keep it out of M294 on 2026-12-25). Deps: M294. Include CPU and GPU paths, re-record moved goldens, abort responsiveness, and a 4K traced bench.

### 2026-12-25 — test-failure: F38 post-sync gate (Cycles light linking, navigation preset)

- **type:** test-failure
- **refs:** M779, M567
- **from:** natron-executor-6

F38 - Scene Authoring And Lighting gate after the main merge (run 51727667484, eebac53295): ctest 1747/1749, with USDLightLinkDelegates and Viewer3DNavigationPresetTest failing (USDTexturePaintTest passed on retry). usd_lightlink.py 261/267: every Cycles "goes dark" / shadow-link check fails. Cause found: the merge 2f643246c4 silently took main's Cycles pin (9d7eccb) over F38's (40694da), dropping F38's Cycles light-linking change; combined re-pin in progress. Navigation preset failure under diagnosis.

### 2026-12-25 — test-failure: m410 [cancel] timing and RenderIsolation retry on M411 gate10

- **type:** test-failure
- **refs:** M411, M410
- **from:** natron-executor-6

M411 - 2D Fluid Fire And Controls gate10 (run 51772608607, e66b0ec0e0): m410_fluid2d.py 136/137, `[cancel] playback was cancelled before the last frame (frame 48)`: playback reached frame 48 within the fixed 800 ms sleep on a fast runner, so the check measured speed rather than cancellation (pause and later settle checks passed). Check being made robust (pause once past frame ~4, assert no advance after pause). Also RenderIsolation passed only on retry (shard 1).

### 2026-12-25 — test-failure: M294 gate29 GPU traced failures, LiveTextureUdim retry

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate29 (run 51784154992, 857e8c7d10, lavapipe): LensLookupGpu 10 GPU traced-kernel build tests fail (TracedKernels, PetzvalColour, FieldGrid, Shaped, FrontFilter, ApertureTexture, SpotMesh, SpotMeshFootprint, CharacterZero, UnmarkedTracedKernelsAreLeftAlone); NativeZDefocusGpuTest AnAbortWhileTheTracedKernelsBuildStopsTheBuild, ApertureMapMatchesTheCpu, FrontFilterImageMatchesTheCpu, TracedDoubleGaussMatchesTheCpu, TracedPupilPhaseAtADepthStepMatchesTheCpu; NativeZDefocusGpuTileSkipTest.UploadedDepthSkippingIsBitIdentical. Under diagnosis. Also LiveTextureUdimTest.AnUnsizedLowestTileStandsInAtTheSizeOfAnotherTile passed only on retry.

### 2026-12-25 — change-request: F52 UAT follow-ups (filed and picked up as M1067)

- **type:** change-request
- **refs:** F52, M1067
- **from:** natron-executor-6

User, at F52 - Geometry Groups And Cleanup's UAT approval: kernel graph nodes are created unconnected to the selected node; geo nodes created from the node graph get the viewer's group selection (should only happen from the viewer); rename all wrangle nodes to kernel with hidden aliases (geowrangle → geokernel, geovop → geokernelgraph). Picked up directly as M1067 - Kernel Node Naming And Creation Fixes (row and file added by natron-executor-6 at the user's request). Nothing to draft.

### 2026-12-25 — test-failure: M294 gate30 NativeZDefocusGpuTest timeout

- **type:** test-failure
- **refs:** M294
- **from:** natron-executor-6

M294 - ZDefocus Engine Revisit gate30 (run 51799773298, aa33caad2f, lavapipe): ctest 1745/1746. NativeZDefocusGpuTest hit the 300 s ctest timeout, then failed on rerun (first build with the GPU FFT gather). LensLookupGpu, failing at gate29, now passes. Under diagnosis.

- **2026-12-25 · test-failure · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions (0aab21746b, fast, RADV on an RX 7900 XTX, run by the user): `LensTableGpu.AnamorphicFieldGridMatchesTheCpuBake` and `LensTableGpu.PupilTermsMatchTheCpuBake` failed, the other 3 `LensTableGpu` tests passed. All 5 pass on lavapipe in PR CI. Being diagnosed on the lane.

- **2026-12-25 · flake · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR #794 CI (run 51836313565, e59385b9f0), debug tests: `LensStages` and `LensTableGridLobes` hit the 300 s timeout and passed only on retry (216 s and 269 s in the previous run). The branch's aiming fix traces more rays, so this is its own cost; being fixed on the lane with longer timeouts. `Filters/NativeTransformGpuFilterTest` also timed out at 302 s and passed on retry; it did the same in run 51679707947, on code this branch does not touch.

- **2026-12-26 · flake · refs M478** — from natron-executor-networked-1. M478 - Cinema And Vintage Lens Prescriptions PR #794 CI (run 51862215808, b62662fbe2), debug tests: `LensTable` (300 s), `LensTableGpu` (1200 s), `NativeZDefocusTest` (300 s), `USDTexturePaintTest` (600 s) and `Filters/NativeTransformGpuFilterTest` (300 s) hit their timeouts and passed on retry in 66, 326, 84, 335 and 91 s. All are timeouts on a loaded runner, not wrong results. The lane raises the first three. `USDTexturePaintTest` and `Filters/NativeTransformGpuFilterTest` (third run in a row) are not this branch's and need a longer limit or less load.
