# M1145 - Interface Icons As SVG

Member of F69 - Vector Icons: branches off and merges into `feature/f69-vector-icons` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E10 - UI Polish.

Moves the interface's remaining PNG icons to themed SVG, so toolbars, menus and viewer buttons are sharp on high-density screens and follow the theme.

## Scope
**In:**
- The merge-operator icons and the other PNGs `GuiApplicationManager::getIcon` still returns, plus the stylesheet's check boxes, scroll bars and tree arrows.

**Out:**
- The splash screen, the app and project icons: M386 - Nucleon Branding And Packaging.
- Node icons: M1137 - Image Node Icons Redrawn and M1138 - USD And Built-In Icons Redrawn.
- The OpenFX logo (`openeffects.png`), which is another project's mark.

**Edge cases:**
- A PNG nothing references is deleted, not redrawn.

## Phase 1145.1: Interface
- [ ] M1145.P1.T1 — Remove unused PNGs
  - files: `Gui/Resources/Images/*.png`, `Gui/GuiResources.qrc`, `Gui/GuiApplicationManager.cpp`
  - approach: for each PNG, `git grep` its name over `Gui`, `Engine`, stylesheets and Python. List the used ones, with where, in the PR body and delete the rest.
  - verify: the build's resource step succeeds and `git grep` finds no reference to a deleted file.
  - size: M
- [ ] M1145.P1.T2 — Merge operator icons
  - files: `Gui/Resources/Icons/natron/` (new `merge-*.svg`), `Gui/GuiApplicationManager.cpp` (about lines 820-915), `Gui/Resources/Icons/SOURCES.txt`, `Gui/GuiResources.qrc`
  - approach: two overlapping shapes, with the result region filled in the accent colour, one per operator, from one template so they differ only by region or mark. Return them through `ThemedIcon`.
  - verify: the Merge node's operator menu shows a distinct icon for every operator.
  - size: L
- [ ] M1145.P1.T3 — Viewer, curve and file icons
  - files: `Gui/GuiApplicationManager.cpp` (about lines 331, 413, 593, 689-716, 788), `Gui/Resources/Icons/natron/`, `Gui/GuiResources.qrc`
  - approach: use a vendored Lucide glyph where one fits, else draw one. Pairs such as zebra on/off use the two-path `ThemedIcon::icon()` overload.
  - verify: each button shows its icon enabled, disabled and checked.
  - size: M
- [ ] M1145.P1.T4 — Stylesheet images
  - files: `Gui/Resources/Images/{checkbox,groupbox,scrollbar,treeview}*`, `Gui/Resources/Stylesheets/`
  - approach: Qt stylesheets take SVG through `image: url()`, but cannot recolour it. Generate the themed variants where the stylesheet is filled with theme colours; if that needs more than a small helper, keep neutral-grey SVGs. No animation change.
  - verify: check boxes in every state, scroll bars and tree arrows are sharp at a device pixel ratio of 2 and correct on a light and a dark theme.
  - size: L
- [ ] M1145.P1.T5 — High-density GUI check
  - files: `Tests/gui/m1145_interface_icons.py` (new)
  - approach: run with `QT_SCALE_FACTOR=2`, screenshot the main window, the Merge operator menu and a panel with check boxes, and fail if `getIcon` returns an icon from a PNG outside the allow-list (the OpenFX logo and app icons).
  - verify: the script passes at scale 1 and 2.
  - size: M

**Verification gate:** full ctest green; `Tests/gui/m1145_interface_icons.py` passes; before-and-after screenshots at scale 2 go to the user with the Feature's UAT.
