# M658 - Double-Click Panel Fallback

Double-clicking a node shows its panel in the Properties pane even when that pane can't be seen (user,
2026-11-29). The fix:

- If the Properties pane exists but isn't visible (a background tab, or a tab widget that has been
  collapsed), double-click brings it to the front.
- If there is no Properties pane in the layout at all, double-click opens the node's panel in a floating
  window, as Ctrl+double-click or the panel's float button already do.

Code (origin/main, 2026-11-29):
- `NodeGraph::mouseDoubleClickEvent` calls `showNodePanel` (`Gui/NodeGraph25.cpp` ~76-141). Without Ctrl
  it calls `setVisibleSettingsPanel(true)` and `Gui::putSettingsPanelFirst`. With Ctrl it calls
  `floatPanel()`.
- The pane is `Gui::getPropertiesBin()` (`Gui/Gui40.cpp` ~555), registered as tab `kPropertiesBinName`.
- `NodeGraph25.cpp` ~100-130 already finds a viewer's parent `TabWidget` and checks its current tab.
- Floating is `DockablePanel::floatPanel` (`Gui/DockablePanel.cpp` ~1422). It toggles, so calling it on a
  panel that is already floating re-docks it.

## Scope

**In:**
- Plain double-click, when the Properties pane's tab isn't current in its `TabWidget`, makes it current.
  If the pane is in a floating window, raise and activate that window.
- When the pane isn't in any `TabWidget` (closed, or never in the layout), plain double-click floats the
  node's panel. If the panel is already floating, it is raised and is not re-docked.
- The same rule for every caller that means "show this node's panel": `Gui::showNodeSettingsPanel`
  (`Gui/Gui15.cpp` ~576, used by the curve editor and dope sheet).

**Out:**
- Ctrl+double-click: unchanged.
- Re-creating a closed Properties pane: not wanted. The floating panel is the fallback.

## Phase 658.1: Fallback

- [x] M658.P1.T1 — Properties pane visibility helper
  - files: `Gui/Gui.h`, `Gui/Gui40.cpp`
  - approach: add `Gui::PropertiesPaneStateEnum getPropertiesPaneState()`, returning
    `eShown | eHiddenTab | eNotInLayout`. Find the pane's parent `TabWidget` (`dynamic_cast` up the parent
    chain, as `NodeGraph25.cpp` ~100-130 does for viewers), check its current widget, and treat a pane with
    no `TabWidget` parent, or one not registered in the layout, as `eNotInLayout`. Add
    `Gui::revealPropertiesPane()`, which makes the tab current and raises its window when it is floating.
  - verify: a GUI script, `Tests/gui/properties_pane_state.py`, run under Xvfb, checks the state in the
    default layout (shown), after another tab is put in front of it in the same pane (hidden tab), and after
    the Properties tab is closed (not in layout). This uses `GuiApp` layout calls or a test-only invoke.
  - size: M

- [x] M658.P1.T2 — Double-click uses the fallback
  - files: `Gui/NodeGraph25.cpp` (`showNodePanel`), `Gui/Gui15.cpp` (`showNodeSettingsPanel`)
  - approach: on the non-Ctrl path, branch on `getPropertiesPaneState()`. `eShown` keeps today's
    behaviour. `eHiddenTab` keeps today's behaviour and then calls `revealPropertiesPane()`.
    `eNotInLayout` calls `ensurePanelCreated()` and then, unless the panel `isFloating()` already, calls
    `floatPanel()`; it raises and activates the floating window either way.
  - verify: extend `Tests/gui/properties_pane_state.py` so that in each of the three states it
    double-clicks a Blur node through synthesized events on the graph viewport. It checks that the
    Properties tab becomes current, or that a floating `FloatingWidget` holding Blur's panel is visible.
    Screenshots go to the user.
  - size: M

**Verification gate:** the build passes, and `Tests/gui/properties_pane_state.py` plus the existing
node-graph GUI scripts pass under Xvfb.
- 2026-12-04 — **The floating panel opens beside the node (user).** Right of the double-click if it fits on that screen, otherwise left; clamped to the screen, never over the viewer or at a fixed spot.
- 2026-12-04 — **Panel clears the node (user).** The floating panel opens just clear of the double-clicked node at default node width (8 px margin), right of it or left if it will not fit.
- 2026-12-05 — **Placement approved (user).** The floating panel 8 px clear of the node, as in the gate screenshot.
