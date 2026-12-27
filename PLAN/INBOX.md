## Pending

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 7 (gate 52109118359 at 0d92940429): NativeZDefocusGpuTest.FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu now hangs past the 60 s GPU watchdog (passed in run 6 on the run-table path) since traced slices go to the GPU FFT; traced 4K benches timed out (900 s); results copy failed (scp closed), the instance was already gone. Opus fixer on FFT batching.

- **test-failure** (2026-12-27, natron-executor-3) refs: (main) — GUI m399_viewer_number_keys fails on main too (seen on an F68 build at main 4aae2a700f): a viewer recreated under a freed name (Viewer1) loses its Python tab binding when the old tab leaves, then closing it throws through Qt and teardown segfaults in GuiApplicationManager::removeShortcutAction. Fix (TabWidget::removeTabToPython skips the del when a newer tab owns the name; ~GuiApplicationManager closes projects first) rides F65 - Edit Mode, commit 842d09c864; lands on main with F65.

- **test-failure** (2026-12-27, natron-executor-3) refs: F65 — ship gate f65-ship-g2 (run 52117514523): GUI m399_viewer_number_keys segfaults (dynamic_cast during widget teardown) when the Viewer tab closes. Owner diagnosing in-lane.

- **2026-12-27 · test-failure · refs M961** — from natron-executor-6. M961 - LensFlare Ghosts For Small-Pupil Lenses gate1 (128a6a47e4): KnobLabelsTest.LabelsMatchScriptNames fails on 12 LensFlare knobs (F31 predates main's test: format knobs, light1*, usd*); ParticleSolverGpuGraphTest.AnAbortDropsTheResidentState failed once then passed (flake, refs M916); m961_small_pupil_ghosts.py 18/19 (Kinoptik Tegea 5.7mm 12 ghost pixels vs a guessed 50 minimum; ghosts visibly present). Fixing.

- **test-failure** (2026-12-27, natron-executor-3) refs: F68 — ship gate f68-ship-g9 (run 52115076522): GeoUsdConvert.VertexNormalsWinOverPrimitiveNormalsWithAWarningNamingN — duplicate-class warning suppressed by the Feature-review change f78546a061. Owner fixing in-lane.

- **2026-12-27 · flake · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate37 (run 52109118359, 0d92940429): 1811/1811; passed only on retry: LensLookupGpu, LiveTextureUdimTest (shard 1), NativeZDefocusGpuTest (shard 2).

- **2026-12-27 · test-failure · refs E14** — from natron-executor-4. M1096 - Gate Flakes Round 4's log scan found a MoonRay MaterialX golden-recording failure that no current milestone owns (scan notes in .local/tmp/m1096-scan/). Needs a row.

- **2026-12-27 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit gate36 (run for 750f93cefb): NativeZDefocusGpuTileSkipTest timed out on both passes (stuck in TracedSkippingIsBitIdentical); LensLookupGpu and NativeZDefocusGpuTest timed out once then passed; USDRenderCyclesGeometrySettingsTest.MotionBlurOffRendersAMovingBallSharp failed once then passed (flake, refs M916). Opus fixer on the TileSkip timeout.

- **test-failure** (2026-12-27, natron-executor-3) refs: M1107 — combined F68 gate f68-int-g5 (run 52063792708): GeoMixedInterpolationRoundTripTest.MergingFaceVaryingAndUniformNormalsGoesBackUnedited — merged round trip authors primvars:tint on /set/uniform. Owner fixing in-lane.

- **test-failure** (2026-12-27, natron-executor-3) refs: M1036 — gate m1036-g3 (run 52056628180): EditModeControllerLabelTest.AClickOnAnotherLabelMovesTheModeWithNoUndoStep and .ARightClickOnALabelKeepsTheModeAndElsewhereExits fail; GUI m1036_knob_label_gestures fails on missing App.clearSelection. Owner fixing in-lane.

- 2026-12-27 — test-failure (natron-executor-3) refs: M1103, M1104, M1105, M1106, M1107 — Combined F68 gate 3 (run 52020202660, f68-integration a78e34bd04, first compiled run): gtests GeoToSceneOverridesTest, GeoMergeTest, USDWriteSessionLayerCheckTest, ExportModes/USDWriteGeometryTest fail (4/41); GUI m1103_geometry_viewer_switch 21 failed (USDRead1 reports an error), m1104_mixed_normals 1 (black pixels on the USDRead view), m1106_removed_attributes 2 (cube not dark), m1107_merge_normals 2 (Flat cube not drawn). New code on its first build; fixes in progress on the member branches.

- **2026-12-26 · test-failure · refs M294** — from natron-executor-6. M294 - ZDefocus Engine Revisit VM run 6: `NativeZDefocusGpuTest.FourKWide22ByFftRunsOnTheGpuAndMatchesTheCpu` fell back to the CPU (fft-cap); traced GPU bench fell back on run-table-over every frame; traced CPU frame 2 381 s with no FFT slices. Opus fixer diagnosing.

- **2026-12-26 · test-failure · refs M653** — from natron-executor-2. M653 - Pipe Label Placement gate2 (run 51972684410, 49ef85378f): ctest 1753/1753; m653_pipe_labels 10 failed (A2/Mask unconnected labels report no text pixels; Vertical connected labels missing at zoom 0.5; script wrongly expected no A2), pipe_grab 1 failed (dot-ring pipe colour sampled #646464 instead of white). Fixing locally.

- **2026-12-26 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 9 (run 52002010551, f24e8f3c05, release, full suite): 1763 of 1765 passed; two failed on both tries. `NativeDefocusTest.GoldenTracedLens` and `NativeZDefocusTest.GoldenTracedLens`: rounding only, at most 4.8e-07, to be re-recorded. `NativeZDefocusTest.GoldenAnamorphicLens`: 798 of 12288 values, up to 0.023, which is not rounding; being diagnosed before anything is re-recorded. The `LensTableGpu` failures of gate 4 are gone.

- **2026-12-26 · change-request · refs M1015, F47** — from natron-executor-8. (1) main's `Tests/gui/node_icons_present.py` fails on GeoPin (F47 - Geometry Pin Alignment): no `.icon` in its NodeSpec, not in `KNOWN_MISSING`, and the Modify-submenu screenshot check ignores `KNOWN_MISSING`. F35 - Pyro's branch (f173427f97) adds GeoPin/RenderOutput to `KNOWN_MISSING` and makes the screenshot check skip them; GeoPin still wants a real icon. (2) F35 - Pyro's branch carries a copy of M1015 - Gate Flakes Round 3's `Gui/SceneViewport.cpp` resync hunk (a226fdb714) because `m404_geo_solver.py` seek-back fails without it; identical hunk, so either merge order is clean.

- **2026-12-27 · test-failure · refs M1057** — from natron-executor-networked-1. M1057 - Faster Anamorphic Lens Tables gate 11 (run 52042669406, 040998193b, release, lens, optics and defocus tests): 65 of 66 passed. `LensTrace.TheCacheTracesLobesOnceForEveryAngle` (LensTrace_Test.cpp:1080) failed on both tries: two tables compared bit for bit differ in values around 1e-23. New since 040998193b. Cause: the test compared a table made with the chief rays solved up front against one made without, which stop at different bits inside one tolerance; each path is identical at any thread count. The test now compares like with like exactly, and across paths within 1e-5 of the extent.

### 2026-12-27 — test-failure: LiveTextureUdimTest flaked again
- type: change-request
- refs: none
- `LiveTextureUdimTest` failed once and passed on retry in M787 - Align And Distribute's gate 7 (run 52050766479), as in the F32 sync gate on 2026-12-26. Not M787's code.

- **2026-12-27 · change-request · refs M1101, M294** — from natron-executor-networked-1. Found while timing M1057 - Faster Anamorphic Lens Tables on an RTX 5070 (Ryzen 9 5900XT): **traced-lens ZDefocus frames are far slower with the GPU on than with `NATRON_GPU=off`**, at 320 x 180, High. Render time per frame, bake included, on / off: Orion 50mm at 0.8 m 20.8 s / 0.47 s; Nanomorph-style 35mm at 0.8 m 41.5 s / 0.40 s, but 0.91 / 0.78 at 7.9 m; Master Anamorphic 50mm at 0.8 m 74.9 s / 0.74 s. The GPU-on racks ran 3 warm-up steps first and may overlap frames; the GPU-off ones did not, so the ratio is not exact. The build before M1057 is slow with the GPU on too (Orion with colour at 7.9 m 82.8 s), so M1057 did not cause it. During one such frame the card was idle and Natron used 11 cores. Cause not known; the halo limits of M1101 - Tighter Traced Lens Halo Limits are one suspect, a slow fallback path is another. Logs: `.local/tmp/m1057/vm8-results/out/`.

- **2026-12-27 · flake · refs M1015** — from natron-executor-8. F35 - Pyro Feature gate (run 52127097020, 32247b13d7): `Tests/gui/m404_geo_solver.py` "[seek] the GUI thread never stalls for 100 ms or more" failed at 145.6 ms (passed at 70.7 ms on run 52007104960 and on 52048115633); timing check on the shared runner.

### 2026-12-27 — follow-up: paste and presets restore read dependencies too early inside groups
- type: change-request
- refs: M1094
- Found while fixing M1094 - Export Prefix Follows Renames. Loading a project restores a group's inner nodes while the group is created, so their read-dependency refresh can arrive before nodes saved later exist. M1094 adds a second refresh after the whole load (`ProjectPrivate::restoreFromSerializedData`). Pasting or applying a preset of a group (`PyNode.cpp:415`, `GraphOpApply`) goes through the same nested restore and has no such second refresh: a pasted network whose inner export flag, Curve Fetch or Image Sample names a sibling pasted alongside it won't follow that sibling until something refreshes it. Add the same post-restore refresh on those paths, with a test.
- applied 2026-12-27: added as M1094.P1.T2.

### 2026-12-26 — test-failure: M490 gate 4 Image Sample failures; PhotoFilterPerf flake
- type: change-request
- refs: M490
- M490 - Curve Sources From Images gate 4 (run 52013287110): `CurveNetImageSample` gtest failed 3 cases (an upstream edit doesn't change the Image Sample's hash; no recook; a render hook never fires); `curve_image_sample.py` 78/1 (Grade2 not constant after the edit); `curve_image_sample_handles.py` 17/2 (handles not drawn or draggable inside a Curve Network). Opus fixer on the first two; handles under investigation (M490.P2.T6 stop-and-report). `PhotoFilterPerf` failed once and passed on retry (unrelated flake).
- applied 2026-12-26: Image Sample hash now moves with its source (4bbf7efcbf, refined in 45950f8bf7 after review); handles script switches to the Sample page (passes locally vs gate 4 AppImage). Verified by M490 gate 6. PhotoFilterPerf flake is unrelated.

### 2026-12-26 — test-failure: M786 drop script Frame All after a tumble (third CI failure)
- type: change-request
- refs: M787
- Tests/gui/m786_drop_to_surface.py failed "[before] Frame All is drawn in the angled view" (64/1) in M787 - Align And Distribute gate 3 (run 51978430838) even after f7676f51bf; it passes locally against the same AppImage. The A key after the tumble drag seems to be lost under the CI display. 7881e0aee8 presses A again up to three times and reports frames swapped; re-gated GUI-only.
- applied 2026-12-26: the script waited for two swaps where this Frame All owes one; fixed on milestone/m787-align-and-distribute to wait on the framed bounds and the drawn camera; gate 5 (52013377996) passed 65/0.

- **2026-12-26 · natron-executor-1 · info · refs: M780**
  M780 - Delegate Light Feature Parity pins these renderer limits as known (no fix in the fork translation layers; the renderer cores lack the feature). Storm: cone softness, focusTint, IES, all shadows, non-latlong domes. Cycles: cylinder lights, diffuse/specular multipliers other than 0, shadow colour/distance/falloff, angular and cubeMapVerticalCross domes. MoonRay: diffuse/specular multipliers other than 0, focus, IES, shadow colour/falloff, non-latlong domes. They are recorded in the M780 Decisions and will be in the USDLight docs' renderer table; any user-facing light docs should cite them.

- **2026-12-27 · natron-executor-1 · failure · refs: M782**
  M782 - Geometry Light Node gate 3 (run 52030142593, release, d31d2f6475): KnobLabelsTest.LabelsMatchScriptNames, USDGeometryLightTest.APatternMatchingNothingAuthorsNothingWithAWarning (:584 prim invalid), and five USDGeometryLightDelegates tests fail; the 3 GUI scripts pass. Owner fixing in-lane (first build of the new tests and fork mesh lights).
