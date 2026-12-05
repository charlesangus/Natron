# M785 - Viewer Surface Snapping

Member of F50 - Set Dressing Tools. It reopens M606 - Viewer Snapping's "no snapping onto geometry" line (user, 2026-12-05). Adds Surface, Vertex and Edge snap modes and an Align To Normal toggle for 3D handle drags, using Hydra picking under the cursor.

Code (origin/main, 2026-12-05):
- `Gui/SceneGizmo.{h,cpp}`: `SnapSettings` (~h:208: mode, gridSpacing, translate/rotate/scale steps), `computeDragChange` (~cpp:787), `roundToGrid` (~cpp:817-834).
- `Gui/SceneViewport.cpp`: snap settings are built around ~:8779-8786. `pickRect` (~:9647) and `pickComponents` (~:9844, which picks points and edges).
- Drag paths: USD prim handles (USDEditTransform, M603), geometry handles (M604), GeoEdit component drags (M605).

## Scope

**In:**
- Snap menu modes, added to Grid and Increments: Surface, Vertex, Edge. Plus an Align To Normal toggle that applies with Surface.
  - Surface: during a translate drag, cast through the cursor with a Hydra pick that resolves depth and normal (`HdxPickHit::worldSpaceHitPoint`, `normal`). The dragged object's contact point goes to the hit.
  - Vertex: the nearest mesh point within 10 px of the cursor (`pickComponents` points).
  - Edge: the nearest point on the nearest edge within 10 px.
- Contact point: Bounds Bottom (default), the bottom centre of the dragged prims' combined bounds along their up axis; or Pivot. It is a menu option, saved as a viewer setting.
- Align To Normal: the dragged object rotates so its up axis (Y by default, set in the menu) follows the hit normal. The rotation about the normal is kept.
- The objects being dragged (and, for GeoEdit, the components being moved) are excluded from the pick.
- Works for USD prim handles, geometry node handles and GeoEdit point drags, like M606. V-hold inverts the toggle as today.
- A small cursor marker shows the snap target (dot for a vertex, short line for an edge, disc on the normal for a surface).

**Out:**
- Snapping during rotate or scale drags: no milestone.
- Headless placement onto surfaces: M786 - Drop To Surface (CPU ray cast, M783 - Scene Ray Cast).
- Snap priorities or gravity: no milestone.

**Edge cases:**
- No hit under the cursor: fall back to the plain drag (and to Grid, if Grid is also on).
- A single-axis drag with Surface: the move stays on the axis, and the snap moves it to the axis point nearest the surface hit along the view ray (project the hit onto the axis line).
- A multi-selection: the combined bounds bottom lands, and every prim moves by the same offset. Align To Normal rotates the group about the contact point.
- The polygon budget is hiding part of a mesh: only drawn geometry can be snapped to (the viewer shows data exactly).

## Phase 785.1: Snapping onto geometry

- [ ] M785.P1.T1 — Snap targets in the gizmo maths
  - files: `Gui/SceneGizmo.{h,cpp}`, `Tests/SceneGizmo_Test.cpp`
  - approach: Extend `SnapSettings` with Surface, Vertex and Edge modes, a contact mode (Bounds Bottom / Pivot), Align To Normal, an up axis, and a `SnapTarget` struct (point, normal, kind) supplied by the caller. `computeDragChange` places the contact point on the target. It projects onto the drag axis for single-axis drags and adds the align rotation (shortest arc from the up axis to the normal) when asked.
  - verify: gtests. A Bounds Bottom drag onto a target at (0,2,0) with normal +Y puts the bounds minimum Y at 2. Align to a 45° normal rotates up onto it. A single-axis X drag with a target off the axis lands at the projected point.
  - size: M
- [ ] M785.P1.T2 — Hydra hit point, normal and component snaps
  - files: `Gui/SceneViewport.{h,cpp}` (pick with depth and normal, exclusion of dragged prims, snap target per mouse move, cursor marker), `Gui/SceneToolBar.cpp` (menu entries), `Engine/Settings.{h,cpp}`, `Tests/gui/m785_surface_snapping.py` (new)
  - approach: Add a single-pixel pick that returns the world hit point and normal (`resolveNearestToCenter`), with the dragged prim paths excluded through the pick's collection. Vertex and Edge use `pickComponents` within 10 px. Build the `SnapTarget` on every drag move. Add the menu entries and settings, and draw the marker.
  - verify: Xvfb script. Drag a cube (USDEditTransform) over a sphere with Surface + Align To Normal: the cube's bounds bottom ends on the sphere surface (distance < 1e-3) and its Y axis is within 1° of the sphere normal there. Vertex snap lands exactly on a mesh point. Screenshot of the menu.
  - size: L

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m785_surface_snapping.py`. `SceneGizmo_Test` passes. Menu and marker screenshots are shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — Reopens M606 - Viewer Snapping's no-geometry-snapping decision. Surface, Vertex, Edge and Align To Normal (user, grill).
- 2026-12-05 — The contact point defaults to the bounds bottom, with Pivot as an option (user, grill).
- 2026-12-05 — Viewer snapping uses Hydra picking, and headless placement uses M783 - Scene Ray Cast (user, grill: "both").
