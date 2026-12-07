# M660 - Scene Graph Unfold One Level

The Scene Graph's Unfold button opens everything below the selected rows. Add a command, with a button,
that opens only the selected rows themselves, one level (user, 2026-11-29).

Code (origin/main, 2026-11-29):
- `Gui/SceneGraphUnfolder.h` has `ModeEnum { eModeUnfoldBelow, eModeUnfoldToKind, eModeFoldBelow }`
  (~136), and `visit()` is in `SceneGraphUnfolder.cpp` ~415-460.
- `SceneGraphPanel::runUnfold` (~1499), the buttons via `addUnfoldButton` (~2372-2385), the row menu
  (~2843-2860) and the key handler (~3340) are all in `Gui/SceneGraphPanel.cpp`.
- The bindings come from `getSceneGraphFoldKeyBindings()` in `Gui/ActionShortcuts.cpp` ~571.

## Scope

**In:**
- An "Unfold Selected" command: opens each selected row, fetching its children lazily, and opens no
  children.
- A toolbar button beside Unfold, a row-menu entry above "Unfold All Below", and a shortcut binding with
  no default key unless one is free in the Scene Graph group. The PR body notes which.

**Out:**
- Payload loading: never, the same as the existing unfold.

## Phase 660.1: Command

- [x] M660.P1.T1 — One-level unfold mode
  - files: `Gui/SceneGraphUnfolder.h`, `Gui/SceneGraphUnfolder.cpp`, `Tests/SceneGraphUnfolder_Test.cpp`
    (or the existing unfolder test; grep `SceneGraphUnfolder` under `Tests/`)
  - approach: add `eModeUnfoldSelected`. In `visit()` it opens the root rows and queues no children. It
    still requests their children, so the arrows and counts fill in. Give it a `progressText` branch.
  - verify: a gtest on a three-level stage. Unfolding one root opens that root and leaves its children
    closed. Unfolding two selected roots opens both.
  - size: M

- [x] M660.P1.T2 — Button, menu and shortcut
  - files: `Gui/SceneGraphPanel.cpp`, `Gui/ActionShortcuts.cpp`
  - approach: add an `"selected"` scope to `runUnfold`, a button through `addUnfoldButton` (lucide
    `chevron-down` beside Unfold's `chevrons-down`; vendor it if it is missing) with the tooltip "Unfold
    Selected: open the selected rows one level", a row-menu action, and a `sceneGraphUnfoldSelected`
    binding.
  - verify: a GUI script, `Tests/gui/scene_graph_unfold_selected.py`, run under Xvfb, selects two rows,
    clicks the button, and checks exactly those two are expanded and their children are not. Screenshot to
    the user.
  - size: M

**Verification gate:** the build passes, and ctest `SceneGraphUnfolder` plus the GUI scripts
`scene_graph_unfold_selected.py` and the existing `scene_graph_*` scripts pass under Xvfb.

## Decisions
- 2026-12-07 — Scope is named `oneLevel` (`selected` already means Unfold All Below). Panel width fix: the toolbar wraps (shared `Gui/FlowLayout.h`, also used by the knob palette) and the inspector tabs scroll, so the panel minimum dropped from 1046 to 423 px and the docked viewer from 116 to 601 px wide at 1920x1080. Review round 1: 4 fixed, 1 deferred (shared check_toolbar helper). Gate4 run 47876987261 GUI 9/9, gate5 run 47889932875 ctest green (known flake). Merged into F44 - UI Polish Batch III as 9dd75fb14b (PR #615).
