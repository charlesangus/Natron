# M655 - Geometry Submenus And Node Icons

Native geometry nodes have no icons, and they sit flat in the Geometry category. Several USD nodes have no
icon either (user, 2026-11-29). This milestone gives Geometry submenus in the same way M520 - USD Toolbar
Category And Submenus did for USD, and draws every missing icon. M520 ships with F36 - UI Polish Batch II,
so this milestone builds on its `PLUGIN_GROUP_USD_*` macros and its submenu icons once F36 has landed.

Scouting origin/main on 2026-11-29 found no `.icon` on any `Engine/Nodes/Geometry/*.h`. The USD nodes
without one are USDRead, USDExpandHierarchy, USDProject3D, USDProjectUV and USDRenderSettings. GeoFile and
GeoFileCache are grouped under `PLUGIN_GROUP_3D`, not Geometry.

## Scope

**In:**
- `PLUGIN_GROUP_GEOMETRY_*` submenu macros in `Global/Macros.h`, with these nodes:
  - **Create:** GeoPrimitive, GeoScatter
  - **Modify:** GeoTransform, GeoEdit, GeoDisplace, GeoNormals, GeoSubdivide, GeoUVProject, GeoDelete
  - **Combine:** GeoMerge, GeoGroup, GeoCopyToPoints
  - **Script:** GeoPython, GeoWrangle
  - **I/O:** GeoFile, GeoFileCache, GeoImportOBJ
  - **USD:** GeoToUSD, USDToGeo
  - Any other geometry-output node on main at claim time (loop Begin/End nodes, GeoCameraProjection and so
    on) goes into the submenu that fits. The PR body lists where each one went.
- An icon for every geometry node and for the five USD nodes above, plus an icon per Geometry submenu.
- `PLUGIN_GROUP_GEOMETRY` is removed as a leaf grouping, so a geometry node on another branch fails to
  compile until it picks a submenu. This mirrors M520.

**Out:**
- Toolbar modes: M656 - Toolbar Context Modes.
- Re-centring existing icons: M654 - Centred Node Icons.
- Old projects: nothing to migrate, since grouping is not saved.

**Assumptions:**
- Icons are drawn as SVG in the style of the existing `NativeNodes/` set: flat, the same stroke weight and
  palette as USDCube and USDCard. Vendored lucide glyphs (ISC/MIT, noted in `Gui/Resources/Icons/SOURCES.txt`)
  may be the base. Each icon is rendered to a 128x128 PNG with centred content.

## Phase 655.1: Submenus

- [x] M655.P1.T1 — Geometry submenu groupings
  - files: `Global/Macros.h`, `Engine/Nodes/Geometry/*.h`, `Gui/GuiApplicationManager.cpp` (group icons
    near `NATRON_PIXMAP_3D_GROUPING`, ~1383)
  - approach: add `PLUGIN_GROUP_GEOMETRY_CREATE`/`_MODIFY`/`_COMBINE`/`_SCRIPT`/`_IO`/`_USD` as
    `"Geometry/<Name>"`. Point each node's `kNodeSpec.grouping` at one, per `## Scope`. Move GeoFile and
    GeoFileCache into Geometry/I/O. Remove the bare `PLUGIN_GROUP_GEOMETRY` define. Map each submenu to a
    lucide icon the same way M520 maps the USD submenus (vendor any missing SVG and add its SOURCES.txt
    line).
  - verify: the build compiles, and a GUI script, `Tests/gui/geometry_toolbar_submenus.py`, run under Xvfb,
    opens the Geometry toolbar button and checks every submenu and node name, and that each submenu has an
    icon.
  - size: M

## Phase 655.2: Icons

- [x] M655.P2.T1 — Icon render script
  - files: `tools/icons/render_node_icons.py` (new), `tools/icons/src/` (new SVG sources)
  - approach: render each `tools/icons/src/<Node>.svg` to `Gui/Resources/Images/NativeNodes/<Node>.png` at
    128x128, using whatever SVG rasteriser is in the natron-dev image (QtSvg through PySide, or
    rsvg-convert). Content is centred on its alpha box, reusing M654's centring function if M654 has merged
    into the Feature branch by then. Otherwise use a local copy, and M654's ctest check covers the result.
  - verify: running it on one sample SVG writes a centred 128x128 PNG.
  - size: M

- [x] M655.P2.T2 — Draw the geometry node icons
  - files: `tools/icons/src/Geo*.svg`, `tools/icons/src/USDToGeo.svg`,
    `Gui/Resources/Images/NativeNodes/Geo*.png`, `USDToGeo.png`, the Qt resource list if it enumerates PNGs
    (`Gui/Resources/*.qrc` or the CMake resource glob; check which)
  - approach: one SVG per geometry node, legible at 18 px (menu) and 24 px (toolbar). Each depicts the
    operation: a points-and-copies motif for CopyToPoints, a lattice for Subdivide, a code glyph for Wrangle
    and Python, and so on. Render them with T1.
  - verify: the PNGs exist, `recentre_icons.py --check` passes if M654 is present, and a contact sheet
    under `build/m655/` (not committed) shows them at 18 and 24 px.
  - size: L

- [x] M655.P2.T3 — Draw the missing USD node icons
  - files: `tools/icons/src/USD{Read,ExpandHierarchy,Project3D,ProjectUV,RenderSettings}.svg`, the matching
    PNGs, and the resource list
  - approach: as T2, matched to the existing USD icon family (USDCube, USDCamera, USDRender).
  - verify: as T2.
  - size: M

- [x] M655.P2.T4 — Wire the icons into the node specs
  - files: `Engine/Nodes/Geometry/*.h`, `Engine/Nodes/Scene/USD{Read,ExpandHierarchy,Project3D,ProjectUV,RenderSettings}.h`
  - approach: add `.icon = NATRON_IMAGES_PATH "NativeNodes/<Name>.png"` to each `kNodeSpec`, mirroring
    `USDCard.h`.
  - verify: a GUI script, `Tests/gui/node_icons_present.py`, run under Xvfb, walks the node menu and fails
    for any native node (`PluginID` from the native registry) whose menu action has a null icon.
  - size: M

**Verification gate:** the build passes. The GUI scripts `geometry_toolbar_submenus.py` and
`node_icons_present.py` pass under Xvfb, plus `node_icon_centring.py` once M654 is on the branch. The user
approves screenshots of the Geometry menu, its submenus and the USD menu showing the new icons.

## Decisions
- 2026-12-07 — GeoForEach/GeoSolver Begin and End stay in Loop (its menu adds them as pairs) but get geometry-style icons. GeoAttribTransfer moved from Combine to Modify: Combine means the output holds geometry from more than one input. The bare macro is renamed PLUGIN_GROUP_GEOMETRY_ROOT.
- 2026-12-07 — **Toolbar menus flow into columns (user):** any toolbar menu taller than the screen lays its entries out in extra columns instead of scrolling. This applies to every toolbar menu, not just Geometry > Modify (about 36 nodes, which scrolled at 1080).
- 2026-12-07 — Gate4 run 47887580199 green (ctest 1322/1322, GUI 7/7; Modify is two columns, 402x1060). After merging F44 (with M659), the merge gate is M656 - Toolbar Context Modes' gate4: M656 contains M655 and the same F44, so M655's merged tree is a subset of that gated tree (PM, saves one cold gate).
- 2026-12-07 — Merged into F44 - UI Polish Batch III as 4db9c89caa (PR #614). F44 had gained M660 since the gate, but M660 shares only the shortcut tables with M655 and M656, which add separate entries, and a trial merge was clean. F44's combined gate covers the final tree (PM, avoids a cascade of cold re-gates).
