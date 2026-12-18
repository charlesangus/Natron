# M824 - Selection Halo Follows Placed Nodes

A main regression: a selected node's highlight halo draws in the wrong place, often around the Viewer node, and at the wrong size even there. The user saw it in M748 - USDRender Progressive Viewer's UAT on 2026-12-06 (inbox entry 2026-12-06T17:30:00Z). Every main AppImage since 2026-12-03 has it. Priority: ahead of ordinary todo work.

Cause, from a code diagnosis (not yet reproduced). M722 - Edges Draw Over Selection Halo (e407ff1d1f, #508) made the halo (`NodeGui::_stateIndicator`, a `NodeGraphRectItem`) a sibling item of the node for every node but a backdrop, and the node moves it by hand in `NodeGui::itemChange` (`Gui/NodeGui.cpp`, the `isStateIndicatorSibling()` switch, ~675-700 on main). That switch only runs for changes Qt reports, and Qt reports `ItemPositionHasChanged` only once `ItemSendsGeometryChanges` is set. `NodeGui::initialize()` sets that flag late (`setFlag(QGraphicsItem::ItemSendsGeometryChanges)`, ~584), after it has already placed the node: `resize()` → `refreshPosition` → `refreshPositionEnd` → `setPos` (~559-575 and ~1691), and `applyNodeGeometryAndOverlayColor()` (~583), which loads the stored position. Any node placed that way (loaded projects, pasted nodes, scripted creates with a position) never syncs its halo, which stays where it was created, near the origin of its group. The flag cannot simply move earlier: `itemChange` also writes the position back to the internal node (`setLayoutFromGuiPosition`), which would clobber the stored position during creation.

## Scope

**In:**
- Syncing the halo's position and transform with the node at the end of `initialize()`, and in `refreshPositionEnd`, so no placement path leaves it behind.
- A GUI regression script (Xvfb) that fails on today's main and passes after the fix: loaded project, pasted nodes, group children.
- Checking the other `initialize()` placement paths: multi-instance children (`onParentMultiInstancePositionChanged`, ~594 and `refreshPosition(p.x(), p.y(), true)` after the flag) and a backdrop, whose halo stays its child and needs nothing.

**Out:**
- Halo stacking against edges and nubs: M722 - Edges Draw Over Selection Halo stands, and `Tests/gui/m722_halo_stacking.py` must keep passing unchanged.
- Moving `setFlag(ItemSendsGeometryChanges)` earlier in `initialize()`.
- Any change to the halo's look, size or colour.

**Edge cases:**
- A node created with no stored position (placed at the graph's default spot) must show its halo right too; the sync is unconditional, not only for loads.
- A node that is hidden at creation (a collapsed or filtered group) keeps `syncStateIndicatorVisibility` behaviour; only position and transform are synced.
- A node inside a group is positioned in the group graph's scene, not the root graph's: the halo's parent is that node's `parentItem()`.

**Assumptions:**
- The diagnosis above is right. Phase 1 reproduces the bug before the fix, and the first task fails if it does not.

## Phase 824.1: Regression script

- [x] M824.P1.T1 — Halo placement GUI regression script
  - files: new `Tests/gui/m824_halo_follows_placed_nodes.py`; `Tests/gui/guitest.py` (lift the halo pixel helpers out of `Tests/gui/m722_halo_stacking.py` if the script needs them: `grab_view`, `device_scale`, `to_device`, `pixel`, `is_white`)
  - approach: model the script on `Tests/gui/m722_halo_stacking.py` and `Tests/gui/m16_project_layout.py` (which saves, `resetProject()`s and `loadProject()`s). Build a small graph (a Grade, a Blur, a Viewer, plus a Group holding two nodes) with every node moved well away from the origin, save it under `$NATRON_GUI_TEST_OUT`, reset and reload it. Then, for each of these, select the node, frame the graph on it and read back the halo, which is white and sits `HALO_OFFSET` (5 scene units) outside the body: (1) a node of the reloaded project; (2) a node pasted at a position (copy and paste through the graph's own keys, as an interactive user would); (3) a node created by script and then moved, as a control that passes today; (4) a node inside the reloaded Group, in the group's own graph; (5) the Viewer node. For each the check is that the halo shows beside the body's left edge (the `halo_beside_rect_left` check of m722) and that no halo shows at the node's creation spot or near the group origin. Use the node's own `getPosition()`/`getSize()` for the expected rectangle, never a stored constant. Print the halo rectangle against the body rectangle in a NOTE line, and a screenshot per case through `gt.shot` for the user.
  - verify: run against the current main AppImage (via `build.sh --gui` or `Tests/gui/run-gui-test.sh`): cases (1), (2), (4) and (5) fail with the halo missing beside the body, case (3) passes. That is the reproduction of the diagnosis. If (1) passes too, stop and record in Decisions that the diagnosis is wrong before the fix task starts.
  - size: M

## Phase 824.2: Fix

- [x] M824.P2.T1 — Sync the halo when initialisation ends and after every placement
  - files: `Gui/NodeGui.cpp` (`NodeGui::initialize`, right after `setFlag(QGraphicsItem::ItemSendsGeometryChanges)` ~584; `NodeGui::refreshPositionEnd` ~1691), `Gui/NodeGui.h` if a small private helper is cleaner
  - approach: right after the `setFlag` call add `if (isStateIndicatorSibling()) { syncStateIndicatorTransform(); }`, which also sets the position (`_stateIndicator->setPos(pos())`). Also call it at the end of `refreshPositionEnd` after `setPos(x, y)`, so a position set while the flag was off, or a position set to the value the node already has, still lands. It is cheap: it runs only for a sibling halo, and `setPos` to an unchanged value is a no-op in Qt. Do not move the `setFlag` call, and do not call `syncStateIndicatorTransform` where `_stateIndicator` may be null (guard with `isStateIndicatorSibling()`, which tests it). Check the multi-instance branch (~594) and the backdrop branch (halo stays a child, so no sync) and say in the commit message that both were read and need nothing more.
  - verify: `Tests/gui/m824_halo_follows_placed_nodes.py` passes every case on the new AppImage, `Tests/gui/m722_halo_stacking.py` and `Tests/gui/m278_selection_highlight.py` still pass, and `NodeGui`-related ctest targets build and pass. A screenshot per script case goes to the user.
  - size: M

**Verification gate:** a remote `build.sh --gui` run with `Tests/gui/m824_halo_follows_placed_nodes.py` and `Tests/gui/m722_halo_stacking.py` green, plus the full ctest suite green. The screenshots of the reloaded project and the Group's children go to the user, who confirms in the UAT build that the Viewer node's halo sits on the Viewer.

## Decisions

- **Reproduction (2026-12-09):** the script (286bd0abe9) run against main 64e5cb41a2's AppImage (run 48316292378) confirms the diagnosis. The reloaded Grade, the Viewer and both reloaded Group children leave the halo at their creation spot; the scripted-then-moved control passes. The pasted node passes on main as well (the paste path already moves the node after the flag is set); the case stays as a guard. The "right side 5 units outside" check was dropped: the real halo reaches about 15.5 units past the body's right edge (measured on the control), so it failed the control too.
- 2026-12-18 — UAT approved by the user; main merged into the branch (27ed5bff7d, import conflict in Tests/gui/guitest.py), merging on green PR CI (PM).
