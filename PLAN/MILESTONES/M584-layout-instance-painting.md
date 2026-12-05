# M584 - Layout Instance Painting

Member of F50 - Set Dressing Tools. This is the core of a port of Solaris Paint Instances, Clarisse's signature set-dressing tool. A USDPaintInstances node owns a PointInstancer and a weighted prototype table, and its viewer brushes place, paint and delete instances on the scene. This milestone ships the node, the brush framework and the Place, Paint and Delete brushes. The other eight Solaris brushes, Edit Last Stroke and Edit mode are M789 - Paint Instances Brush Set. Approved and elaborated 2026-12-05 (user: close the Clarisse set-dressing gaps).

Code and references (2026-12-05):
- `.local/docs/houdini/nodes/lop/paintinstances.md`: Instancer Path, prototypes area (selected rows narrow the brush), brush mode, operation toolbar (Edit Last Stroke, Show Instance Points, Brush Intersection: All / Current Instances / Input Stage, Reset Changes, Debug Brush, Asset Scale). Brush docs under `.local/docs/houdini/nodes/sop/layoutbrush*.md`.
- Ray casting: M783 - Scene Ray Cast. Instance selection and picking: M576 - Point Instance Extract And Prune, M784 - Viewer Instance Picking. Overlap test: M792 - Instance Overlap Removal (`InstanceOverlap` helper).
- Viewer interaction: `Gui/SceneViewport.{h,cpp}` (mouse events, overlays), `Gui/SceneToolBar.cpp`. Brush cursor and stroke patterns: `Engine/GlobalModeStroke.{h,cpp}` and the F11 - Texture Painting surface brush (M429 - GeoAttribPaint Node, on its Feature branch).

## Scope

**In:**
- USDPaintInstances Scene node (USD Edit submenu). It has one Scene input (the ground and existing scene) and authors into its own layer. Knobs:
  - Instancer Path (`instancerPath`, default `/paint/instancer`): if the input already has an instancer there, its points and prototypes are picked up as Solaris does, and painting edits them.
  - Prototype table (`prototypes`): rows of Enabled, Source (Prim / File), Path (a prim path on the input stage, or a USD file to reference under `<instancer>/prototypes/<name>`), Weight (default 1) and Name. Selected rows narrow the brush to those rows. A "Remove" button removes a row's instances but keeps the prototype, as Solaris does. Rows can be dropped in from the Scene Graph and the file browser.
  - Collision Purpose (`collisionPurpose`: Default, Render, Proxy).
  - Brush Intersection (`brushIntersection`: All, Current Instances, Input Stage).
  - Asset Scale (`assetScale`, post-brush uniform scale).
  - Show Instance Points (`showInstancePoints`, viewer markers).
  - Avoid Overlaps (`avoidOverlaps`, off) with Overlap Shape (`overlapShape`: Oriented Box, Sphere, Footprint, Convex Hull), using M792 - Instance Overlap Removal's helper.
  - Min Spacing (`minSpacing`, world units, 0 = off): a cheap point-spacing check that applies even when Avoid Overlaps is off.
  - Reset Changes (button). Re-Project To Surface (button): re-drops every stored point onto the current surface along its stored up axis, through M786 - Drop To Surface's solver, as one undo step.
- Storage: points are baked per stroke into a compact table in the node (position, orient, scale, prototype index, id). It is saved with the project and is stable when upstream changes. Painting is undoable per stroke.
- Brush framework: a C++ `InstanceBrush` interface (begin, move and end stroke, a parameter block, a cursor drawer) with a registry. A Brush tab shows the brush list and the current brush's parameters. C (radial menu) switches brushes, and Shift+B toggles Brush / Edit mode, where Edit mode arrives with M789. Brush presets: duplicate, rename and save a brush's parameter values in user settings.
- Brushes in this milestone, each with every parameter from its Solaris doc:
  - Place: click places one instance; drag sets scale and rotation.
  - Paint: distribution profile inside a world-space radius, density and spacing, random scale and rotation ranges, align to the surface normal or to world up.
  - Delete: removes instances under the brush.
- Every brush casts rays with `SceneRayCaster` at the node's Collision Purpose, against the set Brush Intersection allows.
- Output: a valid UsdGeomPointInstancer with `ids`, rendering in every bundled delegate.
- Docs `Engine/Nodes/Scene/docs/USDPaintInstances.md`.

**Out:**
- Comb, Fill, Line, Nudge, Orient, Replace, Scale and Stack brushes, Edit Last Stroke and Edit mode: M789 - Paint Instances Brush Set.
- Custom user brushes (SOP-network brushes, Debug Brush): no milestone (user, 2026-12-05: built-in only).
- Asset Gallery drag-and-drop into the prototype table: M585 - USD Asset Gallery.

**Edge cases:**
- Painting while the input instancer at Instancer Path is time-varying: the node edits the current frame's arrays and warns that painted points are static.
- A prototype file that fails to load: its row shows an error, and its existing instances are kept.
- Brush over empty space: no hit, so nothing is placed.
- Removing the input's ground after painting: points stay where they were. Re-Project To Surface moves them to the new ground.

**Assumptions:**
- Unconfirmed: viewer redraw after each stroke sample stays interactive with 100k instances on screen through Storm instancing, with the node cooking only its own layer.

## Phase 584.1: Node and storage

- [ ] M584.P1.T1 — USDPaintInstances node, prototype table and point storage
  - files: `Engine/Nodes/Scene/USDPaintInstances.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDPaintInstances.md` (new), `Engine/CMakeLists.txt`, `Tests/USDPaintInstances_Test.cpp` (new)
  - approach: Add the knobs listed under In, the prototype table (a serialized table knob with Prim / File sources) and the baked point table. When cooked, the node authors the instancer (`prototypes` relationship, references for File rows), `positions`, `orientations`, `scales`, `protoIndices` and `ids`. It picks up an existing input instancer at Instancer Path. Reset Changes is included, and the layer memo is keyed on the point table digest.
  - verify: gtests. A node with two File prototypes and a five-row point table authors a valid instancer (`UsdGeomPointInstancer` validation, five ids). An existing input instancer's points are kept and extended. Removing a prototype row removes its instances only.
  - size: L
- [ ] M584.P1.T2 — Weighted prototype choice, spacing and overlap rejection
  - files: `Engine/Scene/InstancePlacement.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/InstancePlacement_Test.cpp` (new)
  - approach: A shared helper used by every brush. Weighted random prototype choice (restricted to selected rows), Asset Scale, a Min Spacing check against existing points through a spatial hash, and Avoid Overlaps through M792's `InstanceOverlap` test with the chosen shape. Deterministic per stroke seed.
  - verify: gtests. Weights 3:1 over 10k picks land within 2% of 75/25. Min Spacing 1.0 rejects a candidate 0.5 from an existing point. Avoid Overlaps rejects a box overlapping an existing instance's box.
  - size: M

## Phase 584.2: Brushes and viewer

- [ ] M584.P2.T1 — Brush framework and viewer state
  - files: `Gui/InstanceBrush.{h,cpp}` (new: interface, registry, presets), `Gui/SceneViewport.{h,cpp}` (mouse routing, cursor overlay, Show Instance Points), `Gui/SceneToolBar.cpp` (Brush Intersection, Asset Scale), `Engine/Settings.{h,cpp}` (presets), the Gui sources list
  - approach: When USDPaintInstances is current, route viewer mouse events to the current brush. Each brush gets the ray caster for the input stage (with this node's instancer added or excluded per Brush Intersection), draws its cursor on the hit surface, and returns point-table edits applied as one undo step per stroke. The node panel's Brush tab lists brushes and shows the current brush's parameters. C opens a radial menu.
  - verify: Xvfb smoke via the next task's script. A build-only check here: the framework compiles with a no-op brush registered.
  - size: L
- [ ] M584.P2.T2 — Place, Paint and Delete brushes
  - files: `Gui/InstanceBrushes/PlaceBrush.{h,cpp}`, `PaintBrush.{h,cpp}`, `DeleteBrush.{h,cpp}` (new), `Tests/gui/m584_paint_instances.py` (new)
  - approach: Implement each brush with every parameter from `.local/docs/houdini/nodes/sop/layoutbrushplace.md`, `layoutbrushpaint.md` and `layoutbrushdelete.md`. Labels match script names.
  - verify: Xvfb script. Paint a stroke across a ground mesh: instances are added only on the mesh, and every instance's base is within 1e-3 of the surface. Ctrl+Z removes the whole stroke. A Delete stroke removes the instances under it. Place with drag sets scale. With Avoid Overlaps on, no two instance boxes intersect. Screenshot.
  - size: L
- [ ] M584.P2.T3 — Re-Project To Surface
  - files: `Engine/Nodes/Scene/USDPaintInstances.cpp`, `Tests/USDPaintInstances_Test.cpp`
  - approach: The button runs M786's `SceneDrop` solver over every stored point (bounds bottom, along the stored up axis, from above) against the current input, then rewrites the point table as one undo step.
  - verify: gtest. Raise the ground by 2 upstream, press Re-Project: every point's base rises by 2.
  - size: M
- [ ] M584.P2.T4 — Parameter audit
  - files: report only (PR body), the `.local/docs/houdini/nodes/lop/paintinstances.md` and the three brush docs, `Engine/Nodes/Scene/USDPaintInstances.h`, `Gui/InstanceBrushes/`
  - approach: Tabulate every Solaris node and brush parameter against its knob and default, and flag gaps.
  - verify: The table covers every parameter heading, and the gaps are justified in `## Decisions`.
  - size: S

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m584_paint_instances.py`. `USDPaintInstances_Test` and `InstancePlacement_Test` pass. The audit table is in the PR body. Screenshots of a painted ground and the Brush tab are shared and collected for F50 - Set Dressing Tools' UAT.

## Decisions
- 2026-12-05 — Approved (user, request to close the Clarisse gaps). Scope widened to the full Solaris Paint Instances port, split into this core and M789 - Paint Instances Brush Set.
- 2026-12-05 — Prototypes come from a table of input prims or USD files, with weights. Gallery drag-and-drop waits for M585 - USD Asset Gallery (user, grill).
- 2026-12-05 — Baked points per stroke, plus a Re-Project To Surface button (user, grill).
- 2026-12-05 — Built-in C++ brushes only. No custom brushes (user, grill).
- 2026-12-05 — Both an Avoid Overlaps toggle (bounds test) and a Min Spacing radius (user, grill).
