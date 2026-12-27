# M787 - Align And Distribute

Member of F50 - Set Dressing Tools. Viewer commands align, distribute and randomize the transforms of a multi-selection of prims or point instances. Each bakes its result into the current USDEditTransform (prims) or M788 - Modify Point Instances (instances) as one undo step.

Code (origin/main, 2026-12-05):
- Selection: a `std::vector<std::string>` of paths in `Gui/SceneViewport.{h,cpp}`, `computeFrameBounds(selection, time)` (`SceneViewport.h` ~:788).
- Writing transforms: the M603 handle path through `getTransformNode` (`SceneViewport.cpp` ~:12231) and `GeoNodeHandle::Binding` (~:18380) into USDEditTransform.
- Instance selection: M784 - Viewer Instance Picking. Instance edits: M788 - Modify Point Instances.

## Scope

**In:**
- An "Arrange" menu in the 3D viewer toolbar and on the viewer's right-click menu:
  - Align Min / Centre / Max on X, Y or Z: to the selection's combined bounds, or to the last selected item (a menu option, "Align To: Selection Bounds / Last Selected").
  - Distribute evenly on X, Y or Z: by bounds centres or by gaps between bounds (option).
  - Randomize…: a popup with translate (per axis ±), rotate (per axis ±degrees, plus "around up axis only"), uniform-scale range, and Seed. It has Apply and Re-roll buttons. Randomize is relative to the current transforms.
- Works on prims (written to USDEditTransform) and on point instances (written to Modify Point Instances' recorded edits). A mixed selection applies to both, as one undo step.
- Each command is one undo step.

**Out:**
- Live arrangement nodes: not chosen (user, 2026-12-05).
- Arranging along a curve or surface: no milestone. M786 - Drop To Surface covers drops.

**Edge cases:**
- Fewer than two items: align and distribute are disabled, and Randomize still works on one.
- Items with time-sampled transforms: the edit is authored at the current frame only, the same as a handle drag.
- An instance selection with no current Modify Point Instances node: the command reports that one is needed, and changes nothing.

## Phase 787.1: Arrange commands

- [x] M787.P1.T1 — Arrange maths
  - files: `Gui/SceneArrange.{h,cpp}` (new; picked up by the glob at `Gui/CMakeLists.txt:22`, add to the `-UPy_LIMITED_API` list at `:25` only if it includes pxr), `Tests/SceneArrange_Test.cpp` (new; `GuiTests_SOURCES` at `Tests/CMakeLists.txt:533`, plus the pxr property list at `:627` if it includes pxr)
  - approach: Pure functions over items `{key, world bounds min/max, world matrix (row-vector double[16], the SceneTransformDrag convention)}` returning a world delta per item (W -> W*delta), the form `SceneTransformDrag::primDeltas` and the instance writer take. Align (min/centre/max on an axis, to the combined bounds or to the last item); distribute (by centres or by gaps, the two end items fixed); randomize (`std::mt19937_64` seeded by Seed mixed with an FNV-1a hash of the item key, so results match across builds; instance keys are instancer + id/copy, never the renumbering `<index>` path).
  - verify: gtests. Three boxes aligned Min X share bounds-min X. Distribute by gaps gives equal gaps. Randomize with seed 1 is identical on two runs and stays within the ranges.
  - size: M
- [x] M787.P1.T2 — Arrange the selection
  - files: `Gui/SceneViewport.{h,cpp}`, `Tests/SceneArrange_Test.cpp` (or a GuiTests file beside the M603/M784 viewer tests)
  - approach: Public `SceneViewport::arrangeSelection(const SceneArrange::Command&)`. (1) Gather items without blocking the GUI: prims from `getSelectionTransformPrims` (`SceneViewport.cpp:10784`, try-lock, report busy) with a world bound per prim from `UsdGeomBBoxCache::ComputeWorldBound` as `computeFrameBounds` does (`:9821`); instances from `readInstancePicks` (`:15574`), instance world transform times the prototype bound. (2) Run the T1 functions. (3) Write inside one `UndoHistory::openStep(label, true)` … `closeStep()` (nested steps join it, `Gui/UndoHistory.h:191-201`): prims as one `SceneTransformDrag` with `primDeltas` to `transformTarget->commit` (`:15251`; policy target `SceneTransformTarget.h:260`); instances converted to instancer space, merged per instancer with `USDModifyPointInstances::mergeInstanceDeltas` (`USDModifyPointInstances.h:217`), written with one `commitRecordedEdits` (`:241`), following `writeInstanceDrag` (`SceneViewport.cpp:15711-15774`). (4) Instances picked and no `instanceEditor()` (`:15540`): warn, write nothing.
  - verify: GuiTests gtest with `SceneTransformRecorder` (`SceneTransformTarget.h:171`) for prims and a Modify Point Instances node for instances: one undo entry; Recorded Edits match the expected text; a mixed selection writes both in one step.
  - size: M
- [x] M787.P1.T3 — Arrange menu and Randomize popup
  - files: `Gui/SceneToolBar.cpp` (one more entry in the `menus[]` loop at `:126-159`, filled from a new `getArrangeActions()`), `Gui/SceneViewport.{h,cpp}` (Arrange actions incl. Align To / Distribute By choices; an "Arrange" submenu in `showContextMenu` after Snapping, `:28365`), `Gui/SceneArrangeDialog.{h,cpp}` (new), `Tests/gui/m787_align_and_distribute.py` (new)
  - approach: Actions call `arrangeSelection`. Align and Distribute are disabled with fewer than two items. The popup: translate ± per axis, rotate ± per axis plus Up Axis Only, uniform-scale range, Seed; Apply and Re-roll; each Apply is one undo step. Labels follow script names. The toolbar still fits 1920x1080.
  - verify: Xvfb script. Select five cubes, Align Min Y then Distribute X: positions match expectations, and one Ctrl+Z each restores them. Repeat with five picked instances and a Modify Point Instances node. Screenshots of the menu and the popup.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m787_align_and_distribute.py`. `SceneArrange_Test` passes. Screenshots are shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — Commands bake into USDEditTransform. There are no live arrangement nodes (user, grill).
- 2026-12-05 — The commands also work on point instances, through Modify Point Instances (user, grill).
- 2026-12-25 — Freshness check against F50: prim writes go through SceneTransformTarget::commit (not getTransformNode/GeoNodeHandle); instance writes through mergeInstanceDeltas + commitRecordedEdits (not applySelectionAction); T2 split into T2 (arrange the selection) and T3 (menu and popup).
- 2026-12-25 — Different moves per prim are stored in one USDEditTransform through a per-prim transform table (user), built in M786 - Drop To Surface's T5; T2 and T3 wait for M786 to merge into F50.
- 2026-12-26 — T2/T3 at 2d2166b732 + review fixes; gate 3 (51978430838) ctest 1769/0, m787 script 167/0; gate 5 (52013377996) m786 script 65/0 after its Frame All wait was fixed (it waited for two swaps where the app owes one). Codex round 1: 3 fixed; 2 declined — arrange on animated prims and instances matches a handle drag exactly (a static offset), as the Scope edge case asks; frame-local instance edits would need a new Recorded Edits format.
- 2026-12-26 — Screenshots OK except placement: node-specific 3D viewer tools go in the viewer's top bar, not the left scene toolbar (user). The Arrange menu moves to the top bar; the right-click submenu stays.
- 2026-12-27 — Top-bar Arrange screenshot approved (user); the left toolbar's pick-component, selection-level and snap buttons are universal and stay there. Final PR CI.

**Shipped:** 2026-12-27 — PR #839 squash-merged into feature/f50-set-dressing-tools as b45258e245 (final PR CI 52113489864 green).
