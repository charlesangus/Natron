# M733 - Pointer-Routed Shortcuts

Keyboard shortcuts go to the panel that last took click focus, so the viewer ignores Tab and its own
shortcuts until you click in it. This milestone routes every panel's shortcuts to the panel under the
pointer, with no click needed, and adds Tab (create node) in the viewer (user, 2026-12-03).

Code (origin/main, 2026-12-03):
- `Gui::keyPressEvent` (`Gui/Gui50.cpp` ~511-688) routes by `_imp->currentPanelFocus` (`GuiPrivate.h`
  ~268), set only by `PanelWidget::takeClickFocus()` (`Gui/PanelWidget.cpp` ~126-141) and
  `Gui::setCurrentPanelFocus` (`Gui50.cpp` ~1161). Escape already uses `qApp->widgetAt(QCursor::pos())`.
- Hover: `PanelWidget::enterEventBase()` (`PanelWidget.cpp` ~88-100) sets mouse-over focus and steals Qt
  focus when `Gui::isFocusStealingPossible()` (`Gui50.cpp` ~1150; false while a QLineEdit/QTextEdit has
  focus). `ViewerTab::enterEvent` and `NodeGraph::enterEvent` call it; `ViewerGL::enterEvent`
  (`ViewerGL.cpp` ~3726) does not, and `ViewerGL` only `setFocus()`es on mouse press (~2294).
- `TabWidget::leaveEvent` calls `QFrame::leaveEvent` by mistake (`TabWidget.cpp` ~2121 area).
- Tab is `kShortcutIDActionGraphCreateNode` in `kShortcutGroupNodegraph`
  (`GuiApplicationManager10.cpp` ~1084), handled only in `NodeGraph::event` (`NodeGraph25.cpp` ~206-224)
  behind `isNodeCreationShortcutTarget()` (~189-198, already pointer-aware). `ViewerTab::keyPressEvent`
  (`ViewerTab10.cpp` ~720) has no create-node case; the 3D view's keys go through
  `SceneViewport::keyPressEvent`.
- `TabMenuBridge::launch(graph, ctx)` (`Gui/TabMenuBridge.cpp` ~451-465) takes a context dict.

## Scope

**In:**
- Every panel (viewer 2D and 3D, node graph, curve and dope sheet editors, properties, scene graph,
  spreadsheet) receives its shortcuts when the pointer is over it, without a click.
- Tab over a viewer opens the node-creation menu at the pointer, in the graph that owns the viewer.
- A Preferences choice, **Viewer Tab Menu Target**: *Graph Selection* (same as Tab in the node graph) or
  *Viewed Node* (filter by and connect to the viewer's active input node, graph selection untouched).

**Out:**
- Rebinding or renaming any shortcut.
- Text-field behaviour changes: a focused text field keeps all keys.

**Edge cases:**
- A text/line edit has focus and the pointer is elsewhere: the field keeps the keys; once editing ends
  (Escape, Enter, click elsewhere) routing follows the pointer again.
- Pointer over no panel (menu bar, a floating dialog, outside the window): fall back to
  `currentPanelFocus`, today's behaviour.
- Floating panels in their own window: the panel under the pointer in that window wins.
- Viewer with nothing connected under *Viewed Node*: behave as *Graph Selection*.
- Modifier forwarding to the first viewer (`Gui50.cpp`) keeps working.

**Assumptions:**
- Unconfirmed: the preference defaults to *Graph Selection*; the user picks the final default at UAT and
  may ask for the other mode to be removed afterwards.

## Decisions

- 2026-12-03 — Pointer routing covers all panels (user): one rule everywhere.
- 2026-12-03 — A focused text field keeps its keys (user).
- 2026-12-03 — Build both Tab targets behind a preference (user: "I'd like to try both to see what feels
  natural").
- 2026-12-04 — Drop the Viewer Tab Menu Target preference; Tab targets by panel and node kind (user):
  2D nodes always connect after the graph selection (also from the 2D viewer); 3D nodes created from
  the 3D viewer go after the viewer's viewed node; from the scene graph or spreadsheet, after the node
  that panel displays; from the node graph, after the selected node. The 3D, scene graph and
  spreadsheet paths already behave this way.

## Phase 733.1: Pointer routing

- [ ] M733.P1.T1 — Route key presses to the panel under the pointer
  - files: `Gui/Gui50.cpp`, `Gui/GuiPrivate.h`, `Gui/PanelWidget.{h,cpp}`, `Gui/ViewerGL.cpp`,
    `Gui/TabWidget.cpp`
  - approach: in `Gui::keyPressEvent`, when `isFocusStealingPossible()`, resolve the panel from
    `qApp->widgetAt(QCursor::pos())` (walk parents with the existing `isPaneChild` helper) and use it
    instead of `currentPanelFocus`; fall back to `currentPanelFocus` when none. Make `ViewerGL::enterEvent`
    (and the scene viewport's enter) call the owning ViewerTab's `enterEventBase()`. Fix
    `TabWidget::leaveEvent`'s base call. Do not change any click-focus behaviour.
  - verify: the build passes and the existing GUI scripts that send keys (grep `QTest.keyClick` /
    `keyPress` under `Tests/gui`) still pass under Xvfb.
  - size: L

- [ ] M733.P1.T2 — Pointer-routing GUI script
  - files: `Tests/gui/m733_pointer_shortcuts.py`
  - approach: under Xvfb at 1920x1080, click the node graph, move the pointer over the viewer without
    clicking, send a viewer-only shortcut (e.g. fit/zoom reset) and check the viewer changed; move over the
    node graph and send a graph shortcut; focus a knob line edit, hover the viewer and type, and check the
    text landed in the field.
  - verify: the script passes under the Xvfb runner and fails on a build without P1.T1 (check once by
    reverting locally, report it).
  - size: M

## Phase 733.2: Tab in the viewer

- [ ] M733.P2.T1 — Viewer Tab Menu Target preference and viewer Tab
  - files: `Engine/Settings.{h,cpp}`, `Gui/ViewerTab10.cpp`, `Gui/ViewerGL.cpp`, `Gui/SceneViewport.cpp`,
    `Gui/TabMenuBridge.{h,cpp}`, `Gui/Resources/TabTabTab/tabtabtab_natron.py`
  - approach: add a choice knob `viewerTabMenuTarget` ("Viewer Tab Menu Target": Graph Selection, Viewed
    Node; default Graph Selection) on the node-graph or viewer preferences page. Handle
    `kShortcutIDActionGraphCreateNode` in `ViewerTab::keyPressEvent`, `ViewerGL::event`'s ShortcutOverride
    and `SceneViewport::keyPressEvent`, launching `TabMenuBridge::launch` on the graph that owns the
    viewer node. For *Viewed Node*, add an optional upstream node to the launch: its output kind becomes
    `selectedKind` and the created node is auto-connected to it, without changing the graph selection.
  - verify: build passes; Python tests cover the upstream-node context key if the menu side changes.
  - size: L

- [ ] M733.P2.T2 — Viewer Tab GUI script
  - files: `Tests/gui/m733_viewer_tab.py`
  - approach: with a Read → Blur → Viewer graph and the Read selected, hover the viewer, press Tab, create
    a Grade: under *Graph Selection* it connects to the Read; switch the preference to *Viewed Node*,
    repeat, and it connects to the Blur while the graph selection is still the Read. Repeat once in the
    3D view with a USD node viewed.
  - verify: the script passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest and the three GUI scripts above pass under Xvfb; the GUI
bench rule applies if the diff touches `Gui/NodeGraph*`. UAT (both Tab targets, pick the default)
collected at F44 - UI Polish Batch III.
