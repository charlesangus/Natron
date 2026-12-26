# M871 - Panels Shrink To Their Pane

A panel must respect the pane it sits in and show what it can in the space it is given (user, 2026-12-09). Today the viewer will not get shorter than roughly 540 px, because its two vertical icon bars (`SceneToolBar`, `SceneDisplayBar`: about 17 fixed 30 px buttons, no scrolling) set its layout minimum, and `ViewerTab::minimumSizeHint()` forces 500x200 in one case. Several other panels hard-code minimums. This milestone adds an overflow bar (buttons that do not fit fold into a `»` menu, as a browser toolbar does), moves the viewer's bars onto it, and removes the hard minimums that stop a pane shrinking.

## Scope

**In:**
- A reusable `OverflowBar` widget, vertical or horizontal.
- The viewer's `SceneToolBar`, `SceneDisplayBar` and `SceneTopBar` on it; `ViewerTab`'s hard minimum removed.
- An audit of every dockable panel's minimum sizes, and removal of the ones that stop the pane shrinking (known: `RotoPanel.cpp:758` tree 350 px, `DeepSampleTable.cpp:171` table 160 px, `KnobDriverRow.cpp:596` 200x200, `DockablePanelTabWidget.cpp:119-121` 300x100 fallback, `TableModelView.cpp:933`, the `min-height`/`min-width` rules in `Gui/Resources/Stylesheets/`).

**Out:**
- Redesigning any panel's layout beyond letting it shrink: content that does not fit scrolls (in an existing or new scroll area) or clips.
- Fixed sizes of individual buttons and icons: a 30 px button stays 30 px; only containers lose their minimums.

**Edge cases:**
- Checkable toggles in the overflow menu show and change the same checked state as their button (both drive the same `QAction`).
- A button with its own menu appears in the overflow menu as a submenu.
- A non-button widget in a horizontal bar (spin box, combo) appears in the overflow menu through a `QWidgetAction`, or stays visible and clips if it cannot be moved; the audit records which.
- The default layout at 1920x1080 must look exactly as it does today: nothing overflows at the default size.

**Assumptions:**
- Qt's splitter lets a pane shrink to the widget's `minimumSizeHint`, so lowering the hints is enough for the splitters in `Gui/Splitter.cpp`.

## Phase 871.1: Overflow bar widget

- [x] M871.P1.T1 — Add an `OverflowBar` that folds trailing buttons into a `»` menu (38a52a4aa8)
  - files: new `Gui/OverflowBar.h`, `Gui/OverflowBar.cpp`, `Gui/CMakeLists.txt` (or the Gui sources list), new `Tests/OverflowBar_Test.cpp` (offscreen Qt, as the other `Gui` widget tests are)
  - approach: a `QWidget` taking an orientation, holding an ordered list of entries (a `QAction` shown as a tool button through `SceneBar::makeIconButton`'s sizing, a separator, a stretch, or a `QWidget` with an optional `QWidgetAction` stand-in). On resize it lays out entries in order and, when they do not fit, hides the trailing ones and shows a `»` tool button at the end whose menu lists the hidden entries (actions directly, buttons with menus as submenus, widgets through their `QWidgetAction`). `minimumSizeHint()` is one button plus the overflow button along the bar's axis, and the bar's thickness across it. `sizeHint()` is the full content. Entries keep their order; nothing reorders by priority.
  - verify: the gtest builds a vertical bar of 12 checkable actions and a separator, resizes it to the full height, then to the height of 5 buttons, and checks the number of visible buttons, that the `»` button appears only in the second case, that its menu holds exactly the hidden actions in order, and that triggering a hidden checkable action from the menu toggles the action and, after growing the bar back, its button shows checked; the same for a horizontal bar; `minimumSizeHint()` along the axis is two buttons' length.
  - size: L

**Phase 871.1 gate:** `OverflowBar*` green.

## Phase 871.2: The viewer shrinks

- [x] M871.P2.T1 — Put the viewer's side bars on `OverflowBar` (942ef0f01a)
  - files: `Gui/SceneDisplayBar.cpp`/`.h` (`QVBoxLayout` with `setFixedWidth(kBarSize)` ~149-370, the marker toggles ~213-229), `Gui/SceneToolBar.cpp`/`.h` (~72-192), `Gui/SceneBarCommon.cpp` (`makeIconButton` ~43-71)
  - approach: replace each bar's `QVBoxLayout` of buttons with a vertical `OverflowBar`, adding every button as its existing `QAction` (create one where a button has none yet, wired to the same slot) so the overflow menu and the button share state. Keep the fixed width and the button order; the trailing stretch becomes the bar's natural end.
  - verify: an Xvfb GUI script `Tests/gui/m871_viewer_shrinks.py` sets the viewer pane to 250 px high and checks the viewer tab's height is at most 250, that the display bar shows its `»` button, and that toggling Normals from the overflow menu changes `settings.shown` the same way as its button (read back through the viewer's Python API or the action's checked state); at the default 1920x1080 layout no `»` button shows.
  - size: M

- [x] M871.P2.T2 — Let the viewer tab and its top rows shrink (fe579de984)
  - files: `Gui/ViewerTab10.cpp` (`ViewerTab::minimumSizeHint` ~1374-1381, the `QSize(500, 200)` case), `Gui/ViewerTab.cpp` (layout ~1039-1043, size policy ~1517), `Gui/SceneTopBar.cpp` (`setMinimumHeight` ~52, `_maxSamples->setMinimumWidth` ~102), `Gui/SceneBreadcrumbBar.cpp:271`, `Gui/InfoViewerWidget.cpp` (~111-179, ~202), the player-controls row built in `Gui/ViewerTab.cpp`
  - approach: return a small minimum from `ViewerTab::minimumSizeHint()` in every case (the bars' minimums plus a viewport of a few pixels). Put `SceneTopBar`'s buttons on a horizontal `OverflowBar`. For the player-controls row and the info bar, let their widgets clip or fold through `OverflowBar` (widgets through `QWidgetAction`) so the tab's minimum width is not the sum of their widths; keep the row heights. Record per row which approach was used in Decisions.
  - verify: the same GUI script also sets the viewer pane to 300 px wide and to 120 px high and checks the tab follows both; screenshots at the default size, at 300 px wide and at 250 px high are shared with the user (`SendUserFile`, one file each).
  - size: L

**Phase 871.2 gate:** `m871_viewer_shrinks.py` green in a remote GUI gate; screenshots shared.

## Phase 871.3: Other panels drop hard minimums

- [x] M871.P3.T1 — Audit and remove the panel minimums that stop a pane shrinking (ded8be9c3f)
  - files: `Gui/RotoPanel.cpp:758`, `Gui/DeepSampleTable.cpp:171`, `Gui/KnobDriverRow.cpp:596`, `Gui/DockablePanelTabWidget.cpp:119-121`, `Gui/TableModelView.cpp:933`, `Gui/Resources/Stylesheets/*.qss` (`min-height`/`min-width` ~103, 142, 497, 508), and whatever `git grep -n -E 'setMinimum(Size|Height|Width)|minimumSizeHint|setFixed(Size|Height|Width)' Gui/` finds on panel containers (properties panel, scene graph, geometry spreadsheet, curve editor, dope sheet, script editor, progress panel, histogram, library panel)
  - approach: for each hit, decide whether it is a container minimum (remove it, or replace it with a scroll area where the content must keep its size) or a fixed control size (keep it). Record the full list with the decision per line in Decisions. A tree or table whose minimum height goes keeps its preferred size through `sizeHint()` so the default layout is unchanged.
  - verify: a GUI script `Tests/gui/m871_panels_shrink.py` docks each panel type listed above into a pane, shrinks the pane to 150x150 and checks the panel's widget geometry fits inside the pane; the default 1920x1080 layout's panel sizes are unchanged (compare widget sizes before and after against the values read on main).
  - size: L

- [x] M871.P3.T2 — Let a pane's tab header shrink below its button row (79c7839919)
  - files: `Gui/TabWidget.cpp` (header row: left corner button, tab bar, float and close buttons ~280-320), `Gui/TabBar.cpp`, `Tests/gui/m871_panels_shrink.py`
  - approach: the header's minimum width is about 170-220 px (the corner, float and close buttons at a fixed size plus the tab bar's minimum), so no pane reaches 150 px wide. Let the tab bar scroll or elide its tabs (`QTabBar::setUsesScrollButtons`/`setElideMode`) down to one tab's minimum, and keep the three fixed buttons at their size, so the header's minimum is the buttons plus a minimal tab bar. If that is still above 150 px, the tab bar collapses to zero width and its tabs stay reachable through the corner button's menu. Buttons keep their fixed size (Out).
  - verify: `m871_panels_shrink.py` drops its header-width allowance and checks every listed pane reaches 150x150 wide and high; at the default layout the headers look as they do today (no scroll arrows, no elided tab labels).
  - size: M

**Phase 871.3 gate:** `m871_panels_shrink.py` green in a remote GUI gate.

**Verification gate:** `OverflowBar*` green; both GUI scripts green in one remote GUI gate; the screenshots approved by the user; PR CI green.

- [x] M871.P3.T3 — Horizontal bars fold into `»` too, and the Scene Graph shrinks properly (user UAT, 2026-12-25) (27a3696ae2)
  - files: Gui/ViewerTab.cpp, Gui/ClippingRow*, Gui/OverflowBar.*, Gui/SceneGraphPanel.cpp, Gui/ProgressPanel.cpp, Gui/InfoViewerWidget.cpp, Gui/CurveEditor.cpp, Gui/SceneTopBar.cpp, Tests/gui/m871_*.py
  - approach: The viewer's horizontal rows (the channels/exposure/render rows and the player row) currently just clip at narrow widths. Put them on a horizontal `OverflowBar`, so controls that don't fit fold into a `»` menu like the side bars do, and apply the same treatment to the other `ClippingRow` users where that makes sense. The Scene Graph panel's body is wrapped in a scroll area, so at small sizes it double-scrolls. Let its tree shrink with its own scroll bars, and fold its header row (Pin, viewer combo, filter, selection mode) instead.
  - verify: gate GUI scripts; the screenshots at 300 px wide show `»` on the horizontal rows; a new Scene Graph shot at about 250x300 is usable
  - size: L

## Decisions

- 2026-12-24 — OverflowBar: a widget added without a `QWidgetAction` stand-in cannot fold. It keeps its place and clips, with the entries before it, and only the entries after it fold, so order is preserved. The phase 1 gate (`OverflowBar*` gtest) is batched into the phase 2 remote gate to save a runner cycle.
- 2026-12-24 — P2.T1: buttons without a `QAction` (show grid, group list, visualisers, tools, node handle, pick modes) fold as menu entries that click the button and mirror its checked state. Giving them new default actions would change their click/toggle handlers. Marker toggles share their existing actions, and menu buttons fold as submenus.
- 2026-12-24 — P2.T2 per row: the first, second and player-controls rows and the info bar clip (a new `ClippingRow` in `Gui/OverflowBar.*`). Their spin boxes, sliders and combos would each need a duplicate widget to fold. `SceneTopBar` folds onto a horizontal `OverflowBar`: menus become submenus, Max Samples becomes a spin-box stand-in, Pause and Render Everything mirror their buttons. Its tool options clip. `SceneBreadcrumbBar` already had a zero minimum width. Phase 1 and phase 2 share one remote gate.
- 2026-12-24 — P3.T1 audit (240 kept, 6 removed, 38 scroll; the full list is in the lane at `.local/tmp/m871-audit.md`). The scroll entries are mostly widgets inside the already-scrolling properties panel. The 4 qss rules are scrollbar and tab minimums and stay. `KnobDriverRow.cpp:596` is in a dialog and `TableModelView.cpp:933` is an in-cell editor; both stay. The script editor, scene graph and geometry spreadsheet scroll below their minimum. There is no library panel, so the asset gallery stands in for it. Adding P3.T2: the pane header (corner, float and close buttons plus the tab bar) keeps every pane above ~170 px wide, which defeats the milestone goal.
- 2026-12-25 — Gate setup failures: both scripts waited on `viewer_up()`, which needs a visible `ViewerGL`. A 3D scene shows `SceneViewport` instead, and the startup project has no Viewer. Fixed in 6fe3573e81, found with a local Xvfb run of the gate AppImage. That run found a real regression: without the bars' minimum, the default split stays 50/50, so the viewer is 447 px tall instead of 747 and both side bars fold at 1920x1080. That breaks the Scope edge case "nothing overflows at the default size". The fix keeps the default viewer height without a hard minimum.
- 2026-12-25 — Default viewer height: there is no layout file. `createDefaultLayout1()` splits the viewer and node graph 50/50, and QSplitter ignores sizeHints after that. The fix (a20d416bdd): the first time the 3D side bars show in a split nobody has sized (no handle drag, not restored from a saved layout), the viewer pane grows once by the height the bars are missing, taken from its neighbours and never below their minimums. This is what the old hard minimum did on first connect, with nothing left behind to stop a later shrink. The 2D default stays 50/50.
- 2026-12-25 — Gate3 green (ctest 1707, viewer 27/27, panels 137/137), and draft PR #816 opened against F51. Claude review round 1 found 1 major, 6 minor and 4 nits: 9 fixed in b5dda6a554, 1 declined (the include is needed), 1 declined by decision. Decision: default panel sizes are checked by ratio bands and the viewer-fits-bars check, not by pixel sizes measured on main, since the viewer default now deliberately differs from 50/50. Gate4 is dispatched.
- 2026-12-25 — P3.T3 (27a3696ae2) adds the `»` fold to the viewer rows, the player row, the Progress header, the node source bars, and the Scene Graph and Geometry Spreadsheet bars. Spin boxes fold as synced copies and combos as submenus. The info row, the curve expression row and the SceneTopBar tool options stay clipping: they are information only or knob widgets with no menu form. The Scene Graph and Geometry Spreadsheet drop the outer scroll wrapper. Gate5 is dispatched.
- 2026-12-25 — Gate6 on ac3c0b552d: ctest 1707, viewer 50/50, and scene_graph_bulk, scene_graph_expand, scene_draw_column and scene_draw_origin all green. The panels script failed 2 checks only because no scene was loaded. That script-only fix (c669a9be3c) was verified with a local Xvfb run against the gate6 AppImage (154/154) instead of a remote re-gate. Scene Graph and viewer screenshots were sent to the user, and review round 2 is running on the P3.T3 work.
- 2026-12-25 — Decision (PM, from gate5): at the default layout, a horizontal viewer row may fold trailing controls into » when the pane is narrower than the row. Before M871 those same controls were cut off (the B-input combo and the row-2 extras at the harness's ~1170 px viewer pane), so folding beats clipping. What must hold is that every control that was fully visible before stays on the bar. The viewer script checks exactly that, and folding goes from the end: Input B and Composite first on row 1; Info Bar, Siblings, Checkerboard and Look first on row 2.
- 2026-12-25 (user): gate7 screenshots OK (Scene Graph at 250x300 and 150 px wide, viewer rows folding).
