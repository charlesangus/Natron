# M656 - Toolbar Context Modes

A mode switch for the left node toolbar (user, 2026-11-29). **Universal** is today's toolbar. **USD** and
**Geometry** replace the toolbar's top-level buttons with that category's submenus, so USD's Prims,
Lights, Cameras and so on become one-click buttons, and the same goes for Geometry's Create, Modify and the
rest. The switch is a mode button at the top of the toolbar, with a menu, and it is remembered across
sessions (user, 2026-11-29).

The toolbar is built in `GuiPrivate::rebuildNodesToolBox` (`Gui/GuiPrivate.cpp` ~606-630), which walks
`appPTR->getNodesMenu()->actions()` and calls `addToolButton` per top-level group. It is re-run on
`pluginsPopulated()` and `nodesMenuRebuilt()` (`Gui/Gui.cpp` ~96).

## Scope

**In:**
- A mode button at the top of the left toolbar, with a menu offering Universal, USD and Geometry. Its icon
  shows the current mode.
- In USD or Geometry mode, one toolbar button per submenu of that category, each with its submenu as an
  instant popup. Nodes that sit directly in the category, with no submenu, get a final button of their own.
- The mode is saved in the user's settings (Preferences, hidden or visible) and restored at launch.
- One shortcut ID per mode, unbound by default, in the Node Graph shortcut group.

**Out:**
- The Tab menu: unchanged in every mode.
- Automatic switching by selection: not wanted (user, 2026-11-29).
- Modes for other categories. The mode list is a small table, so more can be added later.

**Edge cases:**
- A category with no submenus, or one missing because plugins failed to load: its mode falls back to
  Universal and logs a warning once.
- Plugins reloading (`nodesMenuRebuilt`) while in a mode keeps the mode.

## Phase 656.1: Modes

- [x] M656.P1.T1 — Toolbar mode state and rebuild
  - files: `Gui/GuiPrivate.h`, `Gui/GuiPrivate.cpp`, `Gui/Gui.h`, `Gui/Gui20.cpp`
  - approach: add an enum `ToolbarModeEnum { Universal, USD, Geometry }` and a member on `GuiPrivate`.
    `rebuildNodesToolBox` branches on it. Universal stays as today. USD/Geometry find the category's
    top-level action in `getNodesMenu()` by group name ("USD", "Geometry") and call `addToolButton` for each
    child action that has a submenu. Direct leaf actions are collected under a final "Other" button. Add
    `Gui::setToolbarMode(mode)`, which stores the mode and calls `rebuildNodesToolBox`.
  - verify: a GUI script, `Tests/gui/toolbar_modes.py`, run under Xvfb, calls the mode setter through the
    Python binding added in T3 and checks the toolbar button tooltips for each mode against the menu
    structure. Until T3 lands, it can use a `QApplication` widget lookup on the toolbar and a temporary
    test-only `Gui` slot invoked by name.
  - size: M

- [x] M656.P1.T2 — Mode button and persistence
  - files: `Gui/GuiPrivate.cpp` (toolbar construction, `Gui/Gui05.cpp` ~108), `Engine/Settings.h`,
    `Engine/Settings.cpp`, `Gui/ActionShortcuts.h`, `Gui/GuiApplicationManager10.cpp`
  - approach: insert an `AutoRaiseToolButton` at the top of the toolbar, before the plugin buttons, sized
    like them, with an `InstantPopup` menu of the three modes as checkable actions. It is not removed by
    `rebuildNodesToolBox`. Add a secret (non-UI) Settings knob, `nodeToolbarMode`, that is read at Gui
    construction and written by `setToolbarMode`. Register shortcut IDs `toolbarModeUniversal`,
    `toolbarModeUSD` and `toolbarModeGeometry`, unbound. Use lucide icons (layout-grid, box and shapes, or
    the closest vendored ones; vendor any that are missing, with a SOURCES.txt line). The labels and
    tooltips read "Toolbar Mode: USD" and so on.
  - verify: `Tests/gui/toolbar_modes.py` switches the mode through the button's menu, restarts the app with
    the same HOME and checks that the mode was restored. Pre-seed `checkForUpdates=false`. Screenshots of
    each mode go to the user.
  - size: M

- [x] M656.P1.T3 — Python access
  - files: `Gui/PyGuiApp.h`, `Gui/PyGuiApp.cpp`, the Gui typesystem XML, `Tests/gui/toolbar_modes.py`
  - approach: add `GuiApp.setToolbarMode(str)` and `GuiApp.getToolbarMode()`, taking "universal", "usd" or
    "geometry", and raising on anything else. Switch the GUI script to use them.
  - verify: `Tests/gui/toolbar_modes.py` passes using only the public binding.
  - size: M

**Verification gate:** the build passes, and `Tests/gui/toolbar_modes.py` passes under Xvfb at
1920x1080. The user approves screenshots of all three modes.

## Decisions
- 2026-12-07 — Fallback display: when a group has no submenus, the mode button shows the Universal icon and a "(no submenus, showing Universal)" tooltip suffix. The saved mode stays checked and `getToolbarMode()` keeps returning it. A mode change does not update other open windows.
- 2026-12-07 — Review round 1: 3 fixed, 2 declined (restart check is a second window; the VDB script fix belongs here). Gate4 run 47899258490 green (ctest 1323/1323, GUI 11/11) on M656 + M655 + F44 with M659. Merged into F44 - UI Polish Batch III as a7c0f7119a (PR #613, retargeted from M655's branch).
