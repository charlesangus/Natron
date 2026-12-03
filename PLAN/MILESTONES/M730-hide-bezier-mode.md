# M730 - Hide Bezier Mode

F21 - Geometry Operators UAT round 1 (user, 2026-12-03): Bezier curves don't draw their handles and creating them isn't intuitive. Decision: take the curve work out of F21 by removing the Bezier *mode* only — keep GeoCurve and GeoConvert and all the Bezier code in other nodes (dormant), and bring Bezier back with a hull/handle display and an interactive viewer tool in M731 - Bezier Curve Tool after F21 and F40 - 3D Viewer Tools land.

## Scope

**In:**
- GeoCurve: the Type menu no longer offers Bezier (polygon and polyline only); the Bezier-only controls (order, etc.) are hidden.
- GeoConvert: the to-Bezier option(s) are removed from its menu; to-polyline from Bezier stays only if it makes sense with no Bezier source in the UI (decide and record).
- Docs, tooltips, the UAT demo script (`build/appimages/Natron-f21-geometry-operators-demo.py` section 4 "Bezier hull", setup 3, smoke items) and steps (`build/appimages/Natron-f21-geometry-operators.md` setup 3, section 4, the Carve/Resample/Sweep/Revolve/Convert smoke lines, the known-issue line) switch to polylines.
- Tests that create Bezier through GeoCurve/GeoConvert's menus keep working (build Bezier prims directly in C++ tests if needed); GUI scripts updated.

**Out:**
- Removing the Bezier primitive type or the Bezier handling in Carve/Resample/Sweep/Revolve/PolyExtrude/USD export (stays, dormant).

## Phase 730.1: Hide

- [x] M730.P1.T1 — Remove Bezier from GeoCurve's and GeoConvert's menus
  - files: `Engine/Nodes/Geometry/GeoCurve.{h,cpp}`, `GeoConvert.{h,cpp}`, their docs, `Tests/GeoConvert_Test.cpp`, `Tests/GeoBezier_Test.cpp`, any Tests/gui script using Bezier type, the UAT demo script and steps
  - approach: Keep enum values internal so the code paths remain; only the menu entries disappear. Record in Decisions what M731 must restore.
  - verify: ctest green; geometry GUI scripts green; GeoCurve's and GeoConvert's menus show no Bezier.
  - size: M

## Decisions
- 2026-12-03 (user) — Remove the Bezier mode only (not the type or other nodes' Bezier handling); restore it in M731.
- 2026-12-03 (PM, from the implementer) — GeoCurve: Type offers Polygon/Polyline (indices unchanged; Bezier enum internal), default Polyline, Order always hidden, `renderGeometry` ignores types above polyline. GeoConvert: menu keeps only "Bezier To Polyline" (Bezier can still arrive from USD import), `eGeoConvertPolylineToBezier` internal. M731 must restore: GeoCurve's "bezier" Type entry, un-hide Order, widen the type range check in `renderGeometry`; GeoConvert's `polylineToBezier` entry and its direction-range check; the docs sections.
- 2026-12-03 (PM) — Merged into feature/f21-geometry-operators as PR #519 (d7c145edbe) after two green PR CI attempts on run 47190302974.
