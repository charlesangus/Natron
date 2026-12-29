## Pending
- **2026-12-29 · change-request · refs: (new)** From natron-executor-2. `Tests/gui/m214_colour_balance_rgb.py` fails 8 checks on main ("the panel has a 4 Ways tab", "[wheels] the 4 Ways tab shows Global Offset/Shadows Lift/Highlights Gain/Power/Values"): M308 - Knob Label Cleanup (#713, e67cf4223c) renamed the ColorBalanceRGB tab label to "Four Ways" (Engine/Nodes/Color/ColorBalanceRGB.cpp:577) but the script still looks up "4 Ways" (TABS at line 22). Seen in F51 - UI Polish Batch IV gate run 52629350972 and reproduced locally on a pre-fix F51 build; unrelated to F51. Fix: update the script's tab label (script-only).

### change-request — Map-driven GPU nodes: record for the real map range
- refs: M294
- date: 2026-12-29
- from: natron-executor-6

New milestone (investigation first, then fix): several GPU nodes record for a worst-case map range because the map is not visible at record time. IDefocus (Engine/Nodes/Filter/IDefocus.cpp ~1070-1120) records halo/levels for the full Size-at-Black..Size range and falls back to the CPU when the knob halo exceeds 64 (~542, ~1081), though the CPU path already uses the map's tileRange (~1449); IErodeDilate (~1399-1404, 255 cap fallback ~1899), IBlur (~723-726, 512 cap ~752) and EdgeBlur (~351, weight range from Source alpha) gain less. Candidate mechanism: the existing render continuation probe (EffectInstance.h ~3027-3109; RenderContinuation::state → PassGpuIO::continuationState), which M294 - ZDefocus Engine Revisit adopts for Source. Dig into the best solution (user, 2026-12-29): measure how often these maps are GPU-rendered in practice, the cost of losing fusion and forcing a download vs. the worst-case recording, and whether an opt-in "read only if already host-resident" probe mode is worth it. Take M294's VM measurements of the Source probe as input.
- **2026-12-28 · change-request · refs: M1111** For natron-executor-4: add these sightings to M1111 - m404 Seek GUI Stall. F35 - Pyro's final gate on cc3753c4f5 (main merged up to M1130): `Tests/gui/m404_geo_solver.py` failed one check per run, a different one each time: run 52362994619 "[cancel] the GUI thread never stalls for 100 ms or more" at 108.2 ms; GUI-only rerun 52397658763 "[seek] ..." at 100.0 ms. All other 152 checks passed both times.
- **2026-12-28 · flake · refs none** — from natron-executor-2. `USDTexturePaintPart2.AFailedDirectPaintCatchesUpTheStrokesReplayedWhileItRan` failed then passed on retry in two independent remote gates on 2026-12-27/28: M1133 - Anchor UAT Round 2 Fixes gate3 (run 52192100134, F53 base) and M872 - User Knob Sliders And Folding gate3 (run 52307272566, F51 base). Neither branch touches USD texture paint. Failure line: "the render reads what the baker published", expected value 0 vs actual mismatch (timing between the failed direct paint and the replayed strokes). For natron-executor-4's flake milestones.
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

- **2026-12-28 · change-request · refs M1147, M294** — from natron-executor-networked-1. Diagnosis for M1147 - Traced ZDefocus Slower On GPU, on the engine before M294 - ZDefocus Engine Revisit (branch of M1057 - Faster Anamorphic Lens Tables, 743f8e4105). (1) `LensAberration.cpp:616`, `appendLensRunTable`, calls `reserve` with the exact size for every kernel, so the GPU-only run table is copied whole each time: 26 GB of copying for a 52 MB table, about 8 s, reproduced on lavapipe at Orion 50mm, 0.8 m, 320 x 180; on main since M133 - ZDefocus Lens Aberrations. The branch of M294 no longer has that call. (2) `ZDefocus.cpp:2128-2174` builds kernels for depth slices no pixel uses, which the CPU path skips, and passes no cancel callback. Not proven: that these account for all of the RTX 5070's time (one reading showed 11 busy cores, which (1) does not explain). M1057 changes neither; on a real RTX 5070 (Orion 50mm, no colour, frames of 16 and 55 s) exactly one thread was busy in all but the first of 65 samples, about half of them in the copy, most of the rest in trigonometry that looks like kernel building (stripped binary, matched by address), so (1) and a single-threaded (2) are both large; no `GPU render failed`. With colour one frame took 304 s. Data: `.local/tmp/m1057/vm9-results/`. Suggest re-timing on M294's engine before planning more.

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

### 2026-12-28T18:00:00Z — change-request
- refs: M1150
- from: natron-executor-6

Cooke anamorphic/i FF 40mm T2.3 (`tools/optics/patent-lenses/`, reconstructed in M478 - Cinema And Vintage Lens Prescriptions) covers only ~17.2 mm of its 18 mm full-frame half-width along x (≈0.956), at 5 m and near-infinity focus (801² ray grid). `OpticsPatentLenses_Test` records x 0.95 in `kCoverageShortfalls` so a further regression still fails. Redo the reconstruction (or correct its data, cf. M1100 - Correct Four Lens Files) so it reaches its rated frame, then drop the table entry. Also found: `TraceSystem::rayAtFrontSurface` (Engine/Optics/Trace.cpp ~489) probes from z = -1, so on lenses whose concave front surface sags more than 1 mm (e.g. Atlas Mercury 138) rays near the pupil edge start behind the surface and come out invalid; flare grids using it may be affected.
