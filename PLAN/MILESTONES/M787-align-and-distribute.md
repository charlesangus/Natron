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

- [ ] M787.P1.T1 — Arrange maths
  - files: `Gui/SceneArrange.{h,cpp}` (new), `Gui/CMakeLists.txt` or the Gui sources list, `Tests/SceneArrange_Test.cpp` (new)
  - approach: Pure functions taking world bounds and matrices and returning new world matrices: align (min, centre or max to a reference), distribute (centres or gaps), and randomize (seeded `std::mt19937_64`, deterministic per path, so re-applying with the same seed and inputs gives the same result).
  - verify: gtests. Three boxes aligned Min X share bounds-min X. Distribute by gaps gives equal gaps. Randomize with seed 1 is identical on two runs and stays within the ranges.
  - size: M
- [ ] M787.P1.T2 — Menu, popup and writing the result
  - files: `Gui/SceneToolBar.cpp`, `Gui/SceneViewport.cpp`, `Gui/SceneArrangeDialog.{h,cpp}` (new), `Tests/gui/m787_align_and_distribute.py` (new)
  - approach: Add the Arrange menu and the Randomize popup. Apply results to prims through the USDEditTransform knob path and to instances through Modify Point Instances' recorded-edits API, all inside one undo macro.
  - verify: Xvfb script. Select five cubes, Align Min Y then Distribute X: positions match expectations, and one Ctrl+Z each restores them. Repeat with five picked instances and a Modify Point Instances node. Screenshot of the menu and the popup.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m787_align_and_distribute.py`. `SceneArrange_Test` passes. Screenshots are shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — Commands bake into USDEditTransform. There are no live arrangement nodes (user, grill).
- 2026-12-05 — The commands also work on point instances, through Modify Point Instances (user, grill).
