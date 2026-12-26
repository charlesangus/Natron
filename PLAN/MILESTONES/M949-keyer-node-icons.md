# M949 - Keyer Node Icons

Raised by the M317 - Traditional Keyer review (PR #712), natron-executor-3, 2026-12-18.

ScreenKeyer, ScreenPlate and ColorDifferenceKeyer ship with byte-identical copies of the deleted ChromaKeyer icon. This milestone designs three icons, with SVG sources in `tools/icons/src` rendered by `tools/icons/render_node_icons.py`, and shares them as screenshots for the user's sign-off.

Acceptance sketch:
- ScreenKeyer, ScreenPlate and ColorDifferenceKeyer each have their own distinct icon.
- The user has signed off all three from screenshots.

## Scope

**In:**
- Three SVG sources in `tools/icons/src`, rendered with `tools/icons/render_node_icons.py`.
- The rendered icons wired in for the three nodes.
- Sharing the icons with the user, one screenshot per icon, before the UI task is checked off.

**Assumptions:**
- Depends in practice on M317 having landed the three nodes.

## Phase 949.1: Icons

- [ ] M949.P1.T1 — Draw, render and wire icons for ScreenKeyer, ScreenPlate and ColorDifferenceKeyer
  - files: `tools/icons/src/` (three new SVGs), `Gui/Resources/Images/NativeNodes/{ScreenKeyer,ScreenPlate,ColorDifferenceKeyer}.png` (re-rendered), `tools/icons/SOURCES.txt` (credits), the resource list only if a name changes
  - approach: follow M825 - Icons For Remaining Native Nodes' icons end to end (same grey line style, size and `tools/icons/render_node_icons.py` invocation; look at the other keyer icons for the family look). ScreenKeyer: a keyed silhouette over a screen swatch; ScreenPlate: a flat clean-plate swatch; ColorDifferenceKeyer: channel bars with a difference sign. The three must be distinct from each other and from the existing keyers. Render labelled 64 px and 24 px previews under `.local/tmp/m949/` for the user.
  - verify: the three PNGs differ byte-wise; remote GUI gate `Tests/gui/node_icons_present.py` passes; the user OKs the labelled previews.
  - size: M

**Verification gate:** fast build; `Tests/gui/node_icons_present.py` in a remote GUI gate; the user's OK of the icon previews.
- 2026-12-26 (user): icons approved; committed for the gate.
