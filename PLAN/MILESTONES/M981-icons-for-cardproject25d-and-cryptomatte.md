# M981 - Icons For CardProject25D And Cryptomatte

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

CardProject25D (F25) and Cryptomatte (M290) were added without a node icon, so their toolbar menu entries have none. Tests/gui/node_icons_present.py lists them under KNOWN_MISSING (on the F11 - Texture Painting branch; it fails on main without that). F26 - MaterialX Rendering (#635) then added USDMaterialSettings and USDRenderGeometrySettings with no menu icon either: the same test fails on main with `iconless ['USDMaterialSettings', 'USDRenderGeometrySettings']` (seen in the F11 - Texture Painting release gate, run 51192006584), so they are in scope too. Draw an SVG for each of the four nodes under tools/icons/src, render the PNG into Gui/Resources/Images/NativeNodes, set the NodeSpec icon, and remove them from KNOWN_MISSING.
