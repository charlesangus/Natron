# M870 - Point Normals Icon

The 3D viewer display bar's Normals toggle (`eViewerMarkerPointNormals`, drawn from `natron/normals.svg`) shows a thin arc with two vertical arrows, which the user finds confusing (2026-12-09). Redraw it as two points with an arrow standing up from each, so it reads as normals coming off points.

## Scope

**In:**
- A new `Gui/Resources/Icons/natron/normals.svg`, same file name, same size and theming.

**Out:**
- The primitive normals icon (`primitive-normals.svg`) and the other marker icons.

**Edge cases:**
- The icon must stay distinct from `primitive-normals.svg` and `point-markers.svg` at the bar's 24 px size, in both the light and dark themes.


## Decisions

- 2026-12-24 — (user) Make the dots a bit bigger: r=1.6 became 2.4, with the stems starting just above each dot. Otherwise the icon is approved.
- 2026-12-24 — Merged into F51 as 5b1b2d4be2 (PR #786). Gate 3 (run 51594919527) passed m607 68/68; m602 had the same 2 node-handle failures that are already on main (M864).

## Phase 870.1: Redraw the icon

- [x] M870.P1.T1 — Draw two points with an up arrow from each
  - files: `Gui/Resources/Icons/natron/normals.svg` (24x24, stroke-only, `currentColor`), compare `Gui/Resources/Icons/natron/primitive-normals.svg` and `Gui/Resources/Icons/natron/point-markers.svg`; `Gui/SceneDisplayBar.cpp:202` (the toggle row, unchanged), `Gui/Resources/Icons/SOURCES.txt:212` (unchanged unless the licence line needs it)
  - approach: keep the file name so `GuiResources.qrc` and `SceneDisplayBar.cpp` need no change. Two filled dots (circles of radius about 1.75, `fill="currentColor"`) near the bottom, about 8 px apart, each with a straight vertical shaft and an open arrowhead pointing up, the shaft starting just above its dot. Match the stroke width, line caps and joins of the sibling marker icons. Use only `currentColor` for strokes and fills so `ThemedIcon` can tint it. No other shapes; drop the arc.
  - verify: `rsvg-convert -w 24` and `-w 96` render the SVG without errors (in natron-dev), and the 96 px render shows two dots each with an up arrow; an Xvfb screenshot of the 3D viewer's display bar with the Normals toggle off and on is shared with the user (`SendUserFile`).
  - size: M

**Verification gate:** the screenshots above approved by the user; the GUI resource build is green; PR CI green.
