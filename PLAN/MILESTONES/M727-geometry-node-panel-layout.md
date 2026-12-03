# M727 - Geometry Node Panel Layout

F21 - Geometry Operators UAT round 1 (user, 2026-12-03): "need to clean up the node presentation a bit. Twirl downs, dividers, etc to organize and present better." The F21 geometry nodes (GeoAttribBlur/Create/Noise/Promote/Randomize/Transfer, GeoBend, GeoBoolean, GeoCarve, GeoClean, GeoConnectivity, GeoConvert, GeoCurve, GeoDivide, GeoFuse, GeoLattice, GeoMeasure, GeoMountain, GeoPeak, GeoPointDeform, GeoPolyBevel, GeoPolyExtrude, GeoPolyReduce, GeoRay, GeoRemesh, GeoResample, GeoRevolve, GeoSmooth, GeoSort, GeoSweep, GeoTrail, GeoTriangulate, GeoCopyToPoints, GeoAttribCreate and the rest under `Engine/Nodes/Geometry/` added or changed on `feature/f21-geometry-operators`) mostly list their knobs flat.

## Scope

**In:**
- One written layout convention for geometry node panels (in `Engine/Nodes/README.md` or the existing knob-layout doc if there is one): what goes on top (Group/selection, the main operation), when to use a collapsible group (twirl-down) vs a separator/divider vs a page, group naming, default open/closed, `Use <X>` toggle followed by its field, advanced/rarely-used controls in closed groups, output/attribute-naming controls at the end. Base it on the best-organised existing native nodes in this fork (read a few: native Read/Write, scene nodes, Grade-like colour nodes) so geometry panels match the rest of the app.
- Apply it to every F21 geometry node: reorder knobs, add collapsible groups and separators, set sensible default open states. Knob script names, defaults and behaviour unchanged (this fork has no backward compatibility, but scripts and tests use the names).
- A GUI script that opens each node's properties panel and saves one screenshot per node, for the user's review.

**Out:**
- Renaming knobs or changing defaults (already settled in F21 review round 1 and M362/M414/M680).
- Nodes outside F21.

## Phase 727.1: Convention and per-node plan

- [ ] M727.P1.T1 — Write the panel convention and a per-node grouping plan
  - files: `Engine/Nodes/README.md` (or the existing knob layout doc), a plan table in this milestone's Decisions (node → groups/separators/open state)
  - approach: Survey well-organised native nodes, write the convention, then list each F21 node's current knobs and the proposed grouping.
  - verify: every F21 geometry node has a row; the convention covers groups, separators, pages, open state, ordering.
  - size: M

## Phase 727.2: Apply

- [ ] M727.P2.T1 — Reorganise the F21 geometry node panels
  - files: `Engine/Nodes/Geometry/*.cpp` (each node's knob creation), any shared knob helpers
  - approach: Follow the plan table; groups via the existing group/page knob types; no name/default changes.
  - verify: ctest green (knob-name and default tests unchanged); grep shows no knob renamed.
  - size: L
- [ ] M727.P2.T2 — Panel screenshot script
  - files: `Tests/gui/m727_geometry_panels.py`
  - approach: Create each node, open its properties panel, save `m727-<node>.png` (one file per node).
  - verify: GUI gate passes; screenshots sent to the user one file each for sign-off.
  - size: M

## Decisions
