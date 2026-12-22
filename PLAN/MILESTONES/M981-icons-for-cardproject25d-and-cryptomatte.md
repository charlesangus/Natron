# M981 - Icons For CardProject25D And Cryptomatte

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

CardProject25D (F25) and Cryptomatte (M290) were added without a node icon, so their toolbar menu entries have none. Tests/gui/node_icons_present.py lists them under KNOWN_MISSING (on the F11 - Texture Painting branch; it fails on main without that). Draw an SVG for each under tools/icons/src, render the PNG into Gui/Resources/Images/NativeNodes, set the NodeSpec icon, and remove both from KNOWN_MISSING.
