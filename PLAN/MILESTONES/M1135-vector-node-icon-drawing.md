# M1135 - Vector Node Icon Drawing

Member of F69 - Vector Icons: branches off and merges into `feature/f69-vector-icons` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E10 - UI Polish.

Node icons are drawn from SVG at the size they have on screen, so they stay sharp at every node graph zoom. Today every icon, SVG ones included, is rasterised once at 20 px (`NATRON_PLUGIN_ICON_SIZE`) and that pixmap is stretched when you zoom in. This milestone fixes the drawing and moves every node that already has an SVG source onto it; M1137 - Image Node Icons Redrawn and M1138 - USD And Built-In Icons Redrawn supply the rest.

## Scope
**In:**
- Zoom-exact SVG drawing in the node graph, in both node layouts and in the batched low-detail layer.
- Every other place that shows a node's icon accepts SVG.
- SVG node icons globbed into the resources, and existing sources in `tools/icons/src/` used directly instead of their PNG renders.

**Out:**
- New or changed artwork: M1136 - Icon Accent Style, M1137 - Image Node Icons Redrawn, M1138 - USD And Built-In Icons Redrawn.
- Toolbar, viewer and merge-operator icons: M1145 - Interface Icons As SVG.
- PNG icons of third-party OFX plug-ins and users' own PyPlugs keep working, drawn as they are now.

**Edge cases:**
- Very high zoom: the rendered size is capped, and past the cap the largest render is scaled.
- Theme change: every icon redraws in the new text colour.
- Fractional and changing device pixel ratios (a window dragged to another screen): rendered for the new ratio.
- A missing or unreadable SVG hides the icon, as a missing PNG does now.

## Phase 1135.1: Drawing
- [x] M1135.P1.T1 — Draw SVG node icons at their on-screen size
  - files: `Gui/NodeGraphTextItem.{h,cpp}` (`NodeGraphPixmapItem`), `Gui/ThemedIcon.{h,cpp}`, `Gui/NodeGui.cpp` (`createGui`, about line 1357), `Tests/` (the existing ThemedIcon gtest, find with `grep -rl ThemedIcon Tests`)
  - approach: give `NodeGraphPixmapItem` an SVG source (path and logical size; `boundingRect()` stays the logical size, so layout does not move). In `paint()`, take the painter's world scale times the device pixel ratio, round the icon to whole device pixels, and draw `ThemedIcon`'s cached pixmap for exactly that device size, aligned to the device pixel grid. While the zoom is still changing, draw the nearest cached size and repaint once it settles, so a wheel zoom does not rasterise every step. Cap the render at 512 device px. Keep `strokeWidthFor()` on the logical size so line weight does not jump with zoom. The cache is shared by all nodes with the same icon; check `QPixmapCache`'s limit holds a full graph's icons at one zoom.
  - verify: a gtest renders the item at scales 0.5, 1, 2, 5 and 10 and finds the pixmap used has the exact device size, and that a second node with the same icon adds no render.
  - size: L
- [x] M1135.P1.T2 — The low-detail layer draws the same way
  - files: `Gui/NodeGraphLowDetailLayer.cpp` (pixmap collection near line 262 and drawing near line 366)
  - approach: this layer copies `item->pixmap()` and stretches it. For an item with an SVG source, call the same helper T1 adds so both paths draw identical pixels. Icons hidden at low detail stay hidden; the navigator is unchanged.
  - verify: a grab of one node drawn by the scene and by the layer at the same zoom matches exactly.
  - size: M
- [x] M1135.P1.T3 — Every other icon consumer accepts SVG
  - files: `Gui/NodeGui.cpp` (`setPluginIDAndVersion`, about line 6418: loads a `QPixmap` from the path), `Gui/DopeSheetHierarchyView.cpp` (about line 559), `Gui/SceneGraphModel.cpp` (about lines 1878-1883: `QIcon` from PNG paths), `Gui/DocumentationManager.cpp` (serves `.png` only, about lines 470 and 526), `Gui/GuiApplicationManager.cpp` (`pluginMenuIcon`, already SVG-aware, for reference)
  - approach: route each through `ThemedIcon` when `isSvgPath()` is true and redraw on theme change where a pixmap is kept. The documentation server must serve SVG with its MIME type. Then `git grep -n 'IconFilePath'` over `Gui` and `Engine` and fix any consumer missed here.
  - verify: with a node whose icon is SVG, the node, its panel header, the Tab menu, the toolbar menu, the dope sheet, the scene graph and the node's documentation page all show it.
  - size: M

## Phase 1135.2: Sources
- [x] M1135.P2.T1 — Ship SVG node icons and use the existing sources
  - files: `Gui/CMakeLists.txt` (`NATIVE_NODE_ICONS` glob, about line 64), `Gui/Resources/Images/NativeNodes/`, `tools/icons/src/*.svg` (moved), every `.icon = NATRON_IMAGES_PATH "NativeNodes/<Name>.png"` line under `Engine/Nodes` whose source exists, `Engine/AppManager.cpp` (about lines 2366-2411, the ones with a source), `tools/icons/src/SOURCES.txt`, `tools/icons/render_node_icons.py`
  - approach: glob `*.svg` as well as `*.png`. Move each source to `Gui/Resources/Images/NativeNodes/<Name>.svg`, point its node at it and delete the PNG. Move toolset sources beside their PyPlugs the same way. Move `SOURCES.txt` with them and update its paths. Keep `render_node_icons.py` only if something still renders PNGs (documentation or contact sheets); otherwise delete it.
  - verify: `git grep` finds no reference to a deleted PNG; `Tests/gui/node_icons_present.py` passes.
  - size: M
- [x] M1135.P2.T2 — Centring check reads SVG
  - files: `tools/icons/recentre_icons.py`, `Tests/CMakeLists.txt` (the `NodeIconCentring` ctest, about line 744)
  - approach: `--check` measures an SVG by rasterising it with a rasteriser the CI image has (PySide6 QtSvg is always there), using the existing 1 px rule scaled to its 24-unit box. An off-centre SVG fails; the tool never rewrites SVGs. Keep the skip lists, by stem instead of file name.
  - verify: the ctest passes, and fails on an SVG shifted by 2 units.
  - size: M
- [x] M1135.P2.T3 — Sharpness GUI check
  - files: `Tests/gui/m1135_vector_icons.py` (new), `Engine/Nodes/README.md` (icon instructions, about lines 548, 595 and 1737)
  - approach: zoom the graph to 0.5, 1, 3 and 8 on a node with an SVG icon, grab the icon and compare it with a direct `QSvgRenderer` render at that device size. Also time a zoom sweep over a 1000-node graph against the PNG build. Update the README to say icons are SVG.
  - verify: the grabs match within anti-aliasing tolerance at every zoom, and the sweep is no slower than before beyond noise.
  - size: M

**Verification gate:** full ctest green, `NodeIconCentring` included; `Tests/gui/m1135_vector_icons.py` and `Tests/gui/node_icons_present.py` pass under Xvfb; screenshots of a graph at 1x and 6x zoom go to the user with the Feature's UAT.

## Decisions

- 2026-12-31 — P2.T1 landed in e10f50015b (milestone/m1135-vector-node-icon-drawing): 139 native node and 6 toolset icons ship as SVG; 145 PNGs and `render_node_icons.py` removed; 131 nodes with no source stay PNG.
- 2026-12-31 — P2.T2 landed in 736b3f9cce: `--check` measures SVGs (1 unit rule in the 24-unit box). 11 sources were off-centre by 1.1-3 units (their PNG renders had been recentred, not the sources) and were centred with a translate wrapper.
- 2026-12-31 — A local release build in the worktree fails linking `natronlive.imageio.so` (`ld.lld` built without zlib, `--compress-debug-sections`); P1 verifies run on the remote fast tier instead. The quick tier refuses to dispatch because syntax-check can't read `NodeGui.cpp` (no moc file).
- 2026-12-31 — P1.T1-T3 landed in a878d2ed84 and 1a7106021a, P2.T3 in ff04497303, gate fixes in b09241c350 (the zoom settle never started when the previous size was a cache hit; the GUI check cropped with Python's half-to-even rounding). Remote release gate 52912817157: full ctest green apart from those, both GUI checks pass on the re-gate. PR #917 (draft, base feature/f69-vector-icons).
- 2026-12-31 — P1.T2's scene-vs-layer comparison is moot: the plugin icon is hidden at low detail, so the low-detail layer never draws an SVG icon. The gtest that reproduced the layer's transform was removed in review round 1 (7e7abafcb3); the layer still draws through `paintIcon` for any icon it does show.
- 2026-12-31 — Review round 1 (Claude; Codex timed out at 1800 s on the 4,300-line diff): 1 medium (PyPlug panel header got an unthemed raster of the SVG), 8 low; all fixed in 7e7abafcb3. An icon first painted mid-zoom stands in with its normal-zoom render (QPixmapCache can't enumerate cached sizes).
- 2026-12-31 — Merged into feature/f69-vector-icons as 1546209462 (PR #917); main merged into the Feature branch (98d5f3a466). Zoom sweep local A/B: main 8.24/8.52 s vs branch 8.79/7.72 s. PR CI debug Test failed only on main's known flakes (ThumbnailRendererFixture, EdgePolicyMatrix, LiveSessionPersonalViewer, OverlayPointMap, USDTexturePaintPrepare).
