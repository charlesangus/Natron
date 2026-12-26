# M981 - Icons For CardProject25D And Cryptomatte

CardProject25D (F25) and Cryptomatte (M290) were added without a node icon, so their toolbar menu entries have none. Tests/gui/node_icons_present.py lists them under KNOWN_MISSING (on the F11 - Texture Painting branch; it fails on main without that). F26 - MaterialX Rendering (#635) then added USDMaterialSettings and USDRenderGeometrySettings with no menu icon either: the same test fails on main with `iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']` (seen in the F11 - Texture Painting release gate, run 51192006584), so they are in scope too. Draw an SVG for each of the four nodes under tools/icons/src, render the PNG into Gui/Resources/Images/NativeNodes, set the NodeSpec icon, and remove them from KNOWN_MISSING.

## Phase 981.1: Icons

- [ ] M981.P1.T1 — Draw and register icons for CardProject25D, Cryptomatte, USDMaterialSettings and USDRenderGeometrySettings
  - files: `tools/icons/src/` (four new SVGs), `Gui/Resources/Images/NativeNodes/` (rendered PNGs), the resource list that registers them (grep where an existing NativeNodes PNG is listed), each node's NodeSpec icon field, `Tests/gui/node_icons_present.py` (`KNOWN_MISSING`)
  - approach: follow an existing native node icon end to end (grep `tools/icons/src` and `Gui/Resources/Images/NativeNodes` for a recent one, e.g. a 3D or USD node) for style, size and the render command. One SVG per node matching its family's look; render the PNG with the same tool and size; set each NodeSpec's icon; drop the nodes from `KNOWN_MISSING` (on main the two USD settings nodes are not in it: the test just fails). Check main first for any of the four that gained an icon since.
  - verify: remote GUI check `build.sh --gui Tests/gui/node_icons_present.py` passes with no iconless nodes; an Xvfb screenshot of the toolbar menus showing the four icons goes to the user.
  - size: M

**Verification gate:** build; `Tests/gui/node_icons_present.py` passes in a remote GUI gate; the user OKs the icon screenshots.

## Evidence

- F11 - Texture Painting release gate 51416240994 (51f9bd172a): node_icons_present failed on iconless USDMaterialSettings and USDRenderGeometrySettings (from F26 - MaterialX Rendering).
- F11 - Texture Painting release gate rerun 51363616289 (bbc58f4d8b): node_icons_present, same two nodes.
- F11 - Texture Painting release gate 51318715457 (e1ff48da06): node_icons_present, same two nodes.
- F11 - Texture Painting release gate 51224338280 (04d6f34e14): node_icons_present, same two nodes.

## Decisions

- 2026-12-25 (natron-executor-2): cancelled as covered. M825 - Icons For Remaining Native Nodes (#824, merged into F51) added all four icons (CardProject25D, Cryptomatte, USDMaterialSettings, USDRenderGeometrySettings), removed KNOWN_MISSING, and made node_icons_present.py check every native NodeSpec icon statically.
