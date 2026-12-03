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

- [x] M727.P1.T1 — Write the panel convention and a per-node grouping plan
  - files: `Engine/Nodes/README.md` (or the existing knob layout doc), a plan table in this milestone's Decisions (node → groups/separators/open state)
  - approach: Survey well-organised native nodes, write the convention, then list each F21 node's current knobs and the proposed grouping.
  - verify: every F21 geometry node has a row; the convention covers groups, separators, pages, open state, ordering.
  - size: M

## Phase 727.2: Apply

- [x] M727.P2.T1 — Reorganise the F21 geometry node panels
  - files: `Engine/Nodes/Geometry/*.cpp` (each node's knob creation), any shared knob helpers
  - approach: Follow the plan table; groups via the existing group/page knob types; no name/default changes.
  - verify: ctest green (knob-name and default tests unchanged); grep shows no knob renamed.
  - size: L
- [x] M727.P2.T2 — Panel screenshot script
  - files: `Tests/gui/m727_geometry_panels.py`
  - approach: Create each node, open its properties panel, save `m727-<node>.png` (one file per node).
  - verify: GUI gate passes; screenshots sent to the user one file each for sign-off.
  - size: M

## Decisions
- 2026-12-03 (PM, P1.T1) — Convention written to `Engine/Nodes/README.md` ("Panel layout"): nodes with about eight controls or fewer stay flat; order selection → main operation → secondary twirl-downs (named by what they control, script name = camelCase label, never `group`) → advanced (closed) → output names last; only the main section opens by default; separators split runs inside a section, none next to a twirl-down; `Use <X>`/`Output <X>` toggle right before its field. Per-node plan for the 36 F21 geometry nodes kept at `.local/tmp/m727-plan.md` (18 grouped, 11 separators only, 7 already fine; GeoTimeShift drops out with M726). Shared `geoOpsAdd*Knob` helpers (`GeoAttribOpsCommon.h` ~108–119) need group-taking versions plus `geoOpsAddGroup`/`geoOpsAddSeparator`.
- 2026-12-03 (user) — Hide mode-dependent groups that don't apply (Fuse snap modes, Boolean depth matching, Trail velocity, PolyExtrude spine). Disable a field while its `Use <X>` toggle is off, on every F21 node. Keep existing pages (GeoBoolean 2, GeoPolyExtrude 5); organise within each page only.
- 2026-12-03 (user) — Approved all 40 panel screenshots ("The panels are good").
- 2026-12-03 (PM) — Merged into feature/f21-geometry-operators as PR #518 (f0857c0b67) after two green PR CI attempts on run 47162889031.
