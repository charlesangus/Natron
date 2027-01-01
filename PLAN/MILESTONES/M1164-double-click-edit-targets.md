# M1164 - Double-Click Edit Targets

In the 3D viewer a single click selects a prim and nothing more (for example for creating a node on the selection), and a double click targets it for editing: the node that made it is selected and opened, so its handles show under the transform tools. A prim no node owns, such as one from USDRead, gets handles directly, and a drag goes to an edit node. With a clear target there is nothing left for the Viewer 3D Transform Target preference to decide, so it goes. This builds on M1163 - Node Transforms In Viewer, where the selected node owns the handles. Line numbers are from main 65851c8230.

## Scope

**In:**
- Single clicks, marquees and Scene Graph panel selections only select. They no longer show transform handles.
- A double click on a prim targets it. If a node with its own transform made it, that node is selected in its graph and its settings panel opens.
- A double click on a prim that is already part of a multi-selection targets the whole selection. One drag moves each prim through its own node or a shared edit node, in one undo step.
- An unowned prim's drag goes to the open USDEditTransform that already moves it, else to a new one. The new node is selected and opened, so the next drag edits it.
- Native geometry follows the same rule: a double click targets the picked components. The nearest GeoTransform that matches them is selected and opened; without one, the drag inserts a GeoTransform with its group set from the pick.
- The Viewer 3D Transform Target preference and its Open Edit Node and Always Edit Node behaviour are removed.

**Out:**
- Double clicks in the Scene Graph panel; no milestone.
- Component drags on a viewed GeoEdit, which keep working on a single click (M605 - GeoEdit Component Transforms' behaviour).
- Changing which nodes offer handles: M1163 - Node Transforms In Viewer and M613 - Geometry Node Handles Rollout.
- Reading or migrating the old preference value: the fork keeps no backward compatibility.

**Edge cases:**
- The Select tool is active: a double click targets, selects and opens, but the tool stays Select, so no handles show until a transform tool is chosen.
- A double click on empty space clears the target. The handles go back to the selected node, if it has any.
- Selecting a different node in the graph drops the target. The selection the double click itself made does not.
- The first click of a double click replaces a multi-selection with one prim, so the selection from before that click decides what is targeted, and it is restored.
- A mix of owned and unowned prims: the owner nodes are all selected and only the double-clicked prim's node opens. Unowned prims share one edit node.
- The owner is a file USDCamera with Edit Transform off: it is selected and opened, and M1163's message shows. No edit node is made.
- The owner is a Replace-mode USDEditTransform: that node is selected and opened.
- A double click on a handle, or under a paint, GeoPin or UV tool or a node overlay, stays that tool's own press.
- The scene is still loading at the double click: it waits for the pick, as single clicks do.
- A targeted prim that leaves the scene: its handles go, and a drag cannot start on it.
- A new edit node's insertion and first drag stay one undo step. Undo removes the node and shows no handles.

**Assumptions:**
- Double click is free in the 3D view: `SceneViewport` has no `mouseDoubleClickEvent`, so Qt sends the second press to `mousePressEvent` today.

## Phase 1164.1: Click selects, double click targets

- [x] M1164.P1.T1 — Keep an edit target apart from the selection
  - files: `Gui/SceneViewport.h`/`.cpp` (`transformablePrims` ~4751 and the node target list M1163.P2.T5 adds, `setSelection` ~22212, `refreshTransformHandles` ~24672), `Tests/SceneViewport_Test.cpp`
  - approach: add `setEditTarget(paths)` and `clearEditTarget()`. Handle paths come from the persistent paths, then the edit target, then the selected nodes. Picked prims are no longer a source. Remember the set of selected nodes at the time the target was set, or the set the double click makes, and drop the target when the graph's selection becomes a different set. Compare sets rather than using a one-shot flag, because `NodeGraph::selectionChanged` arrives later from the event loop. Publish the target as `natronSceneEditTarget`.
  - verify: gtests: `selectPaths()` alone gives no handles; `setEditTarget()` does; changing the stub node selection drops the target; Persistent keeps it.
  - size: L

- [x] M1164.P1.T2 — Target what a double click hits
  - files: `Gui/SceneViewport.h`/`.cpp` (new `mouseDoubleClickEvent`; `mousePressEvent` ~26837, `mouseReleaseEvent` ~27154, the `deferredSelections` replay), `Gui/ViewerTab.cpp` (`createSceneViewport`), `Tests/SceneViewport_Test.cpp`
  - approach: treat a left double click that matches the Select binding as a target request, once the handles, overlays, paint, GeoPin and UV tools have had the press as `mousePressEvent` gives it to them. Keep the selection from before the first click of the pair. If the prim hit was in it, restore it and target all of it; otherwise target the prim alone. Queue the request with `deferredSelections` when the pick is busy. Resolve owners through a callback `ViewerTab` sets, which calls `findSceneTransformOwner()` with the viewer's evaluation context, selects the owner nodes in their graph and opens the panel of the double-clicked prim's node (`openSettingsPanel()` in `Gui/SceneTransformTarget.cpp` ~401 shows how). Never change the tool.
  - verify: gtests with synthetic mouse events and a stub callback cover one prim, one of three selected prims, empty space, a prim outside the selection, and the Select tool staying active. `python3 tools/ci/local/syntax-check.py` passes on the touched files.
  - size: L

- [x] M1164.P1.T3 — Target picked geometry components on double click
  - files: `Gui/SceneViewport.cpp` (`resolveGeoHandle` ~24468, `refreshGeoHandles` ~24570, the component pick in `mouseReleaseEvent`), `Tests/GeoTransformHandles_Test.cpp`
  - approach: in the geometry context a double click makes the component selection from before the first click the target when it holds the component hit, else the component hit; in Objects mode the target is the whole geometry. Find the GeoTransform with `findGeoHandleOwner()` and hand it to P1.T2's callback. Without one, show the handles at the target's centre with `creates` set, so the release inserts a GeoTransform as Always Edit Node did. Outside a viewed GeoEdit, a single-click pick shows no handles.
  - verify: gtests: a single pick shows no handles; a double click with a matching GeoTransform targets it; without one, the drag inserts a GeoTransform whose group holds the pick, in one undo step; a viewed GeoEdit's picked components still drag after a single click.
  - size: M

**Phase 1164.1 gate:** ctest's `SceneViewport`, `SceneGizmo` and `GeoTransformHandles` suites pass.

## Phase 1164.2: Remove the target preference

- [x] M1164.P2.T1 — Drop the preference and the paths only it reached
  - files: `Engine/Settings.h` (~563, ~923 and the enum), `Engine/Settings.cpp` (~1687-1713, ~2411, ~3591), `Gui/SceneTransformTarget.h`/`.cpp` (`commit`, `resolvePlacers`, `matchesExactly`), `Gui/SceneViewport.cpp` (~24502-24540, ~24593), `Tests/SceneGizmo_Test.cpp`
  - approach: delete the knob, the enum and its getter. Keep the Owner branch of `commit()` and `resolvePlacers()` as the only path, and delete the Open Edit and Always Edit branches and whatever only they used. In `resolveGeoHandle()` keep the owner search, then the insert that Always Edit Node did. Rename `SceneTransformPolicyTarget` to say what it does now that there is no policy. `createEditNode()` and `createGeoTransformAfter()` also select the node they make. Update the doc comments and tooltips that describe the setting.
  - verify: `git grep -iE "Viewer3DTransformTarget|TransformPolicy"` finds nothing outside `Tests/gui`. The owner, unowned and mixed commit gtests pass, and a new one checks that a second drag after an inserted edit node reuses it.
  - size: L

**Phase 1164.2 gate:** ctest is green with the preference gone.

## Phase 1164.3: Scripts and docs

- [x] M1164.P3.T1 — Move the existing GUI scripts to double-click targeting
  - files: `Tests/gui/scene_transform_policies.py` (rename to `scene_transform_targets.py`), `scene_transform_widgets.py`, `m603_combined_handle.py`, `m604_geo_handles.py`, `m606_viewer_snapping.py`, `m625_geo_handle_guard.py`, `m626_geo_viewer_features.py`, `m879_paint_node_handle.py`, all in `Tests/gui/`; `Tests/gui/guitest.py`
  - approach: add one double-click helper to `guitest.py` that sends press, release, double-click and release, and use it wherever a script clicks a prim or component and then expects handles. Remove every use of the `viewer3DTransformTarget` parameter. Drop the Open Edit and Always Edit sections, whose behaviour is gone, and keep the owner, Replace-mode, unowned and undo checks. Leave `m602_viewer_toolbars.py` to M864 - USDEditTransform Handles After Rename and `m605_geoedit_transforms.py` alone, unless they fail for this reason.
  - verify: `git grep -n viewer3DTransformTarget -- Tests/gui` finds nothing, and the listed scripts print no FAIL line in this milestone's gate run.
  - size: M

- [x] M1164.P3.T2 — GUI script and docs for double-click targeting
  - files: creates `Tests/gui/m1164_double_click_target.py`; the 3D viewer's user documentation if the repo has such a page, else the `Engine/Nodes/Scene/docs/USDEditTransform.md` page
  - approach: with a USDCard and a USDRead merged into the viewer and the Transform tool active, check that: a single click on the card selects its prim and draws no handles; a double click selects and opens the card's node and draws handles; dragging writes the card and adds no node. Check that a double click on the USDRead prim and a drag insert one selected, open USDEditTransform, and that a second drag reuses it. Check a marquee over both, a double click on one, and one drag that moves both, undone in one step. Check that the Select tool stays Select, that empty space clears the target, and that selecting another node drops it. Take one screenshot of the handles after a double click.
  - verify: `tools/ci/remote/build.sh release --gui Tests/gui/m1164_double_click_target.py` prints no FAIL line.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests` with `--gui` for `m1163_node_transforms.py`, `m1164_double_click_target.py`, `m605_geoedit_transforms.py` and every script P3.T1 lists (under its new name) shows zero FAILED and zero FAIL lines.

## Decisions

- 2026-12-29 (user) — Single click selects, double click targets for editing: a click must stay safe for selection-driven work such as creating nodes, and double click makes it easy to reach the node that made a prim.
- 2026-12-29 (user) — The Viewer 3D Transform Target preference goes, leaving "owner, else an edit node": it was confusing, and the reference app has no such setting. This replaces the preference from M230 - 3D Transform Widgets and M604 - GeoTransform Viewer Handles' 2026-11-25 decision to follow it.
- 2026-12-29 (user) — Geometry with no matching GeoTransform gets a new one on drag, to match the stage's edit node.
- 2026-12-29 (user) — A double click on a prim in a multi-selection targets the whole selection: multi-prim moves stay possible.
- 2026-12-29 (user) — A double click leaves the Select tool active: tools change only when the user changes them.
- 2026-12-29 (user) — Picked geometry components follow the same single and double click rule as prims.
- 2026-12-31 — Phase 1164.1 is committed as c7ec345194 on milestone/m1164-double-click-edit-targets. Its gtests live in `Tests/SceneGizmo_Test.cpp` (fixtures `SceneEditTargetTest` and `SceneEditGeoTargetTest`), not in the files the tasks name, because that file already has the view fixture with a stubbed node selection. A double click on a prim with no owner leaves the graph selection as it is. In the geometry context a double click sets only the geometry target. A test-only pick override, `setPickOverrideForTests`, feeds picks to a view that is never shown.
- 2026-12-31 — Phase 1164.2 is committed as f44fb1b367. `SceneTransformPolicyTarget` is now `SceneTransformOwnerTarget`. A node that `createEditNode()` or `createGeoTransformAfter()` inserts joins the graph selection rather than replacing it, so the owners a mixed double click selected keep their handles. The "Nothing to move" geometry message is gone, because only Open Edit produced it. P3.T1 also covers `m1163_node_transforms.py`, `m860_geo_drag_preview.py` and `m919_zero_net_drag.py`, which set the preference too.
- 2026-12-31 — Phase 1164.3 is committed as 69da503c4c. `m860_geo_drag_preview.py` selects Xform in the graph rather than double-clicking a point cloud, and `m879_paint_node_handle.py` targets through the `setEditTarget` slot because it never clicks. There is no 3D viewer user page, so the docs went to `USDEditTransform.md`. The gate also runs `m864_edit_transform_rename.py`, which reads the handles.
- 2026-12-31 — Gate 1 (run 52954249351, fast, ctest only) built cleanly. `SceneEditGeoTargetTest` timed out on all four tests: under Storm, `pickAwaitsFill()` held queued component picks in a view that was never shown, so they never ran. Fixed in 6cca836a1c: a test pick override skips the fill wait. Gate 2, the release verification gate, is running.
- 2026-12-31 — Gate 2 (run 52977001576) passed all 1905 ctest tests and 12 of 15 GUI scripts. Fixed in 2e20243a23:
  - Product: removed a rule that showed the selected USDEditTransform's op handles when it owned every targeted prim. It broke detached handles, pivot-move and the centre box, and it went against the target-before-selection order. The Node Handle tool still shows op handles.
  - Scripts: `m1164_double_click_target.py` and `scene_transform_targets.py` start from a clean selection and place the light clear of the box in Replace mode. Both pass locally with the gate 2 AppImage. Gate 3 is running.
- 2026-12-31 — Gate 3 (run on 2e20243a23) passed: ctest 1905/1905 and all 15 GUI scripts. PR #926 opened as a draft into F59. Review round 1 (Claude opus) found 1 high and 6 low; all 7 are fixed in 8b151c56f5. The high one: in the geometry context, a GeoTransform selected in the graph beat the double-click target, so a target with no matching GeoTransform dragged the selected node instead of inserting one. Gate 4 is running.

- 2026-12-31: PR #926 merged into F59 as 59d5ead05e (PR CI 53041355590 green).
