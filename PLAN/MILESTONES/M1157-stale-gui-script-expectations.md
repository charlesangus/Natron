# M1157 - Stale GUI Script Expectations

Three GUI scripts fail on main because product changes left their expectations behind. Only the scripts change.

## Scope

**In:**
- `m214_colour_balance_rgb.py` looks for the "4 Ways" tab, which M308 - Knob Label Cleanup (e67cf4223c) renamed "Four Ways" (`Engine/Nodes/Color/ColorBalanceRGB.cpp:577`). 8 checks fail (run 52629350972).
- `geometry_toolbar_menu.py` and `geometry_toolbar_submenus.py` don't list GeoPin, which sits in Geometry > Modify since F47 - Geometry Pin Alignment (run 52241267115).

**Out:**
- Icons for GeoPin and RenderOutput. `node_icons_present.py` lists both in `KNOWN_MISSING` since F35 - Pyro (895548222d), and M1138 - USD And Built-In Icons Redrawn draws them.

## Phase 1157.1: Script updates

- [ ] M1157.P1.T1 — m214 script uses the Four Ways label
  - files: `Tests/gui/m214_colour_balance_rgb.py` (`TABS` at 22, lookups and check texts at 171-296, docstring), `Tests/Native/NativeColorBalanceRGB_Test.cpp` (comments at 251 and 270)
  - approach: replace "4 Ways" with "Four Ways" everywhere; keep the `4ways` screenshot suffix.
  - verify: the script passes locally under Xvfb against a current main AppImage.
  - size: S
- [ ] M1157.P1.T2 — Geometry menu scripts expect GeoPin
  - files: `Tests/gui/geometry_toolbar_menu.py` (`GEOMETRY_IDS`), `Tests/gui/geometry_toolbar_submenus.py` (`SUBMENUS`, Modify)
  - approach: add "GeoPin" to both lists.
  - verify: both scripts pass locally under Xvfb against a current main AppImage.
  - size: S

**Verification gate:** `tools/ci/remote/build.sh fast --gui "Tests/gui/m214_colour_balance_rgb.py Tests/gui/geometry_toolbar_menu.py Tests/gui/geometry_toolbar_submenus.py Tests/gui/node_icons_present.py"` green, or `--from-run` a current main build with `--gui-ref` set to the branch; PR CI green. No UAT.
