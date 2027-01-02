# M1116 - GeoPaintSurface

Member of F48 - Scatter Toolkit, and the last of the Meadow parity work (user, 2026-12-26). GeoPaintSurface makes a flat polygon surface by painting: strokes in the 3D view add area, erase strokes cut it away, and the result is a surface to scatter on. This milestone also runs the whole scattering workflow end to end.

References and code (origin/main cd500e4239, 2026-12-26):
- Source: https://github.com/beatreichenbach/houdini-meadow (GPLv3); `node/paint_surface_state.py` is its viewer tool in plain Python.
- Brush in the 3D view: `Engine/Nodes/Geometry/GeoAttribPaintInteract.{h,cpp}` (stroke, resize, evaluation) and `Gui/GeoAttribPaintTool.cpp` (events, cursor, target node).
- Flat polygon booleans: `geoMeshArrangement` (`Engine/Geo/GeoMeshArrangement.h` ~:174) and `Engine/Nodes/Geometry/GeoBoolean.{h,cpp}`. Dissolving shared edges: `GeoDivide`. Triangulating with holes: `GeoTriangulate`.
- Geometry files: `Engine/Geo/GeoFileFormat.h`.

## Scope

**In:**
- GeoPaintSurface geometry node, no required input. Knobs:
  - Reset All Changes (button).
  - Stroke: Radius (1), Resolution (8: segments of the round caps and joins), Projection Center (0,0,0), Projection Direction (0,1,0).
  - Brush: Paint Color (0.4, 0.8, 0.4), Erase Color (0.8, 0.4, 0.4), Opacity (1). These style the stroke preview only.
  - Snapshot: Geometry File, Move Stash To New File, Load Stash From File.
- Viewer tool, active while the panel is open: left drag paints, Ctrl + left drag erases, the mouse wheel and Ctrl+Shift drag resize (Shift with the wheel is finer), a click paints one disc. A ring cursor lies on the projection plane. A translucent preview follows the stroke. A hint line lists the keys. Node-specific buttons go in the 3D viewer's top bar.
- Each stroke is one undo step and is saved with the project. Resizing is one undo step per drag.
- Output: one polygon per connected area, with holes bridged so every polygon is simple, all facing Projection Direction.
- An end-to-end scattering example and the final parity audit.

**Out:**
- Painting onto a curved surface: the source paints on a plane too. Use GeoScatter's projection-plane mode (M742 - GeoScatter Houdini Parity), or GeoRay, to carry points onto terrain. Painting density on a mesh is GeoAttribPaint.
- Variable density inside the painted area: the mask nodes of M1113 - Geometry Mask Nodes.
- Pen pressure for Radius: no milestone.

**Edge cases:**
- Changing Projection Center or Direction after painting: the existing area stays where it was; only new strokes use the new plane.
- An erase stroke on empty space: no change and no undo step.
- A stroke that crosses itself: filled once, with no holes at the crossing.
- The view ray parallel to the plane or pointing away from it: no cursor, no stroke.
- Areas on different planes: never merged with each other.
- Zero-length Projection Direction: node error.

**Assumptions:**
- Unconfirmed: the mesh arrangement handles many exactly coplanar overlapping triangles fast enough for an interactive stroke end. If it does not, M1116.P1.T1 works in 2D plane coordinates with its own polygon union instead.

## Decisions

- 2026-12-26 — The result is stored as polygons after each stroke, not as a list of strokes to replay, so long sessions stay fast (planner, as the source does).

## Phase 1116.1: Surface and node

- [x] M1116.P1.T1 — Planar stroke polygons and booleans
  - files: `Engine/Geo/GeoPlanarSurface.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoPlanarSurface_Test.cpp` (new)
  - approach: pure functions: turn a polyline, radius and resolution into its swept outline with round caps and joins; union it with, or subtract it from, a planar polygon set; dissolve inner edges; bridge holes. Points closer than a tenth of the radius are dropped from the stroke first.
  - verify: gtests: one straight stroke has the area of a rectangle plus the two caps to 1e-4; two overlapping strokes have the union's area; an erase through the middle gives two polygons; a ring keeps its hole; 200 random strokes give valid, simple polygons whose area matches a sampled estimate within 1%, and the last union takes under 100 ms.
  - size: L

- [x] M1116.P1.T2 — GeoPaintSurface node and storage
  - files: `Engine/Nodes/Geometry/GeoPaintSurface.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoPaintSurface.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoPaintSurface_Test.cpp` (new)
  - approach: the knobs, the painted surface saved in the project as compact geometry data, `applyStroke(points, erase)` as one undoable change, Reset All Changes, and the Snapshot buttons through the geometry file writers. After Move Stash To New File the node reads the file and the project holds only its path.
  - verify: gtests: a stroke applied, undone and redone; the surface survives project save and load exactly; move to a file and load back are lossless; an unreadable file errors and keeps the last surface.
  - size: M

- [x] M1116.P1.T3 — Viewer brush
  - files: `Gui/GeoPaintSurfaceTool.{h,cpp}` (new), `Gui/SceneViewport.cpp`, `Gui/CMakeLists.txt`, `Tests/gui/m1116_paint_surface.py` (new)
  - approach: follow `GeoAttribPaintTool`'s structure: target node by open panel, view ray to plane, cursor ring, a preview built with T1's outline function in the paint or erase colour, commit on release. Only the preview updates while dragging; the node cooks once, at the end of the stroke.
  - verify: Xvfb script: paint two crossing strokes, erase across them, undo twice, resize with the wheel; check polygon counts and areas through the Python API. Captioned screenshots of the preview and the result.
  - size: L

## Phase 1116.2: Workflow and audit

- [x] M1116.P2.T1 — End-to-end scattering example
  - files: `Tests/gui/m1116_scatter_workflow.py` (new), `examples/` (new small project, following the examples already there), the scattering docs page
  - approach: a terrain grid; GeoPaintSurface for the area; GeoScatter on a projection plane onto the terrain; GeoMaskBuilder, GeoMaskByFeature and GeoMaskByCurve chained; GeoPrune; GeoPointTransform; GeoCluster and GeoPrototypes; GeoFrustumCull; GeoCopyToPoints onto small built-in shapes. Add a docs page describing the workflow, linked from each node's page. No downloaded assets.
  - verify: the script builds the graph and renders in Storm without errors; editing the terrain in one corner leaves points elsewhere exactly where they were; captioned screenshots.
  - size: M

- [x] M1116.P2.T2 — Parity audit of the whole toolkit
  - files: report only (PR body); the Scope In lists of M742, M1113, M1114, M1115 and M1116, and their node headers
  - approach: re-check the source repository for releases newer than its 2026-11-22 push, list any new parameter or tool, then tabulate all eleven tools and their parameters against our nodes with every deliberate difference and its reason.
  - verify: all eleven tools are covered with no unexplained gap; anything new upstream is reported to the user.
  - size: M

**Verification gate:** release build, full ctest including the two new tests, and `--gui` running `Tests/gui/m1116_paint_surface.py` and `Tests/gui/m1116_scatter_workflow.py`; the parity table is in the PR body with no gaps; no docs page, tooltip, example or comment names the source tools or Houdini; UAT collected at F48 - Scatter Toolkit.
- 2027-01-01 — Implemented in 67c238774c + 84ba202e83 (milestone/M1116-geopaintsurface); the first implementer hit its turn cap after P2.T1's example, a second finished the docs links and the parity audit (.local/tmp/f48/m1116-parity-audit.md, for the PR body): nothing missing; label differences in GeoPointTransform (Rotation/Scale variance labels lack the prefix), the frustum-cull camera knob labelled Camera Path, and GeoScatter's Plane Scale sizing one tile (PM).
- 2027-01-01 — Output shape (user): one polygon per connected area with holes bridged, as Scope says, verified against the upstream tool's network (boolean → divide with Remove Shared Edges → hole, Break off). A Triangulate toggle (off) gives triangles. GeoScatter and the geometry-to-USD bridge get proper triangulation of concave polygons in this batch, so paint-then-scatter and the 3D view are right for concave input from any node (PM).
- 2027-01-01 — Concave display (user): left as is. Scatter ear-clips concave and bridged polygons (747faf1b0a, Engine/Geo/GeoSampler); Hydra fan-triangulates n-gons (pxr hd/meshUtil.cpp _FanTriangulate), so concave faces from any node still display wrong in Storm and Cycles until the follow-up M1221 - Concave Faces Display Correctly; GeoPaintSurface's Triangulate tooltip points users to it for a correct view (PM).
- 2027-01-01 — Screenshots accepted (user). Merged into the F48 branch with batch 2: PR #950 as e799184cd3 (gate 3 53176533507 + PR CI 53205660603 green).
