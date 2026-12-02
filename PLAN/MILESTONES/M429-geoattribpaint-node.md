# M429 - GeoAttribPaint Node

A port of the Attribute Paint SOP for native geometry. It paints point attributes such as `Cd`, masks or any float or integer attribute with brushes in the Viewer's 3D view, and outputs the geometry with the painted attributes (user, 2026-11-14, M427 - Native Geometry Texture Painting grill). It is the geometry-output sibling of `GeoTexturePaint`, which outputs UDIM textures. Every control of the SOP is ported with its default (source: `.local/docs/houdini/nodes/sop/attribpaint.md`), and the node follows `PLAN/DECISIONS/2026-11-08-native-geometry-follows-sops.md`. Member of F11 - Texture Painting, and it merges into that branch.

Strokes are recorded the way the SOP records them. Each stroke stores its brush settings and, for every sample, the camera, the screen position, the hit position and normal, the hit primitive with its barycentrics, and the `uv` at the hit. The node keeps a per-point cache of painted value and mask for each attribute. The output is the input with every listed attribute set to `lerp(input, value, mask)` per point. When the cache is missing, bypassed or stale, the strokes are replayed on the current input by the Recache Method. Brush hit-testing is CPU ray casting on the node's input through M315 - Direct Texel Painting's Embree `PaintMeshIndex` (`Engine/Nodes/Scene/PaintMeshIndex.h`). It does not use M361 - Geometry Point Editing's GPU picking (see Decisions). From M53 - Projected Texture Painting, the viewport pen plumbing is reused: the camera pose from `SceneViewportRenderer::getViewPose`, tablet pressure and `paintTimestamp`, and the paint-node provider pattern (`Gui/SceneViewport.cpp:17224-17303`, `Gui/ViewerTab.cpp:1634-1650`). M53's RotoPaint brush knobs and stroke items are not reused, because the SOP's brush is a 3D point stencil, not an image dab.

Acceptance sketch:
- Painting `Cd` on a `GeoPrimitive` grid in the 3D view sets the attribute on the points under the brush, with the SOP's falloff, opacity and mode controls.
- Painting a new float attribute creates it with the SOP's default. Strokes persist, replay and undo.
- The output geometry carries the attribute downstream (`GeoToUSD` shows it as a primvar).

## Scope

**In:**
- `GeoAttribPaint` node (`PLUGIN_GROUP_GEOMETRY`) with one required Geometry input, "Source", and Geometry output. `NodeSpec.geoGroupKnob = "group"` with `geoGroupClasses = eGeoGroupClassPoints`, so the group picker and reselect from M361 and M608 work on it.
- Every SOP control as a knob. Labels are the readable script names. Defaults marked † are PM defaults, because the docs give none (see Decisions):
  - Main page: `group` "Group" (point pattern, ""). `displayGroup` "Display Group" (off). `paintOnDisplayedNode` "Paint on Displayed Node" (off). `attribute` "Attribute" (choice filled from the Attributes table, first row). `resetAllChanges` "Reset All Changes" (button).
  - Brush page:
    - Operations: `lmbOperation` "LMB Operation" (Paint FG), `shiftLmbOperation` "Shift LMB Operation" (Smooth†), `ctrlLmbOperation` "Ctrl LMB Operation" (Erase†), `mmbOperation` "MMB Operation" (Paint BG†), `shiftMmbOperation` "Shift MMB Operation" (Smooth†), `ctrlMmbOperation` "Ctrl MMB Operation" (Erase†). Each offers Paint FG, Smooth, Erase, Sample FG, Paint BG and Sample BG.
    - `paintMode` "Paint Mode" (Over, Add, Maximum, Minimum, Multiply; Over†). `shape` "Shape" (Volume, Surface, Screen, Fill, Nearest Point; Surface†).
    - Values: `fgColor` "FG Color" (1, 0, 0†), `bgColor` "BG Color" (0, 0, 0†), `fgFloat` "FG Float" (1†), `bgFloat` "BG Float" (0†), `fgInteger` "FG Integer" (1†), `bgInteger` "BG Integer" (0†).
    - Size and falloff: `radius` "Radius" (0.1†, world units). `spraySize` "Spray Size" (50† px). `opacity` "Opacity" (1†). `softEdge` "Soft Edge" (0.5†).
    - Restrictions and pen: `connectedOnly` "Connected Only" (off†), `frontFaceOnly` "Front Face Only" (off†), `visibleOnly` "Visible Only" (off†), `visibilityBias` "Visibility Bias" (0.01†), `opacityPressure` "Opacity Pressure" (1†), `radiusPressure` "Radius Pressure" (0†), `showBrushPath` "Show Brush Path" (off†).
  - Attributes page: `attributes` "Attributes", a `KnobRowTable` with columns "Attribute Type" (tag `type`: `color`, `float` or `integer`) and "Attribute Name" (tag `name`). It defaults to one row, `color` `Cd`†. `resetAttribute` "Reset Attribute" is a button that resets the attribute chosen in Attribute. The SOP's per-row Reset maps to this button. Its per-row Rename maps to editing the Attribute Name cell (see Decisions).
  - Symmetry page: `enableMirroring` "Enable Mirroring" (off†), `origin` "Origin" (0, 0, 0†), `direction` "Direction" (1, 0, 0†).
  - Recache page:
    - Cache: `recacheMethod` "Recache Method" (Original Values, Re-Send Rays, Primitive UV, Texture UV; Original Values†). `recacheStrokes` "Recache Strokes" (button). `savePointCacheToProject` "Save Point Cache to Project" (on†). `bypassPointCache` "Bypass Point Cache" (off†). `updatePointCacheOnStroke` "Update Point Cache on Stroke" (on†). `clearStrokeHistory` "Clear Stroke History" (button).
    - Files: `strokesFile` "Strokes File" and `bakedGeometryFile` "Baked Geometry File" (output file knobs, ""). Buttons: `moveStrokesToFile` "Move Strokes to File", `loadStrokesFromFile` "Load Strokes from File", `moveBakedGeometryToFile` "Move Baked Geometry to File" and `loadBakedGeometryFromFile` "Load Baked Geometry from File". These are the SOP's two stashes and their Snapshot buttons.
    - Hidden knobs, secret and not animated: `strokeGeometry` "Stroke Geometry" holds the committed strokes. `bakedGeometry` "Baked Geometry" holds the point cache; it is hash-exempt and does not evaluate on change. `activeStroke` "Active Stroke" holds the open stroke.
    - Not knobs: Intersect Geometry, because Paint on Displayed Node reads the viewer's detail live. Active Stroke Stencil, because it lives in node memory.
- Stroke model, brush stencil, paint operations and the four recache methods, as pure engine code with gtests.
- Point cache: held in memory and keyed by input point count and stroke-set hash, persisted to `bakedGeometry`, replayed automatically when missing or stale.
- Strokes and baked cache stored as `.ngeo` details (`geoFileEncode`/`geoFileDecode`), base64 in the hidden knobs, and as files for the file knobs.
- Viewer painting: LMB and MMB with Shift and Ctrl choose the operation. Brush resize is Ctrl+Shift+LMB drag or Ctrl+Shift+wheel. Tablet pressure works. One undo step per stroke. A brush cursor and the brush path are drawn. While painting is active, the attribute is visualized (float as grey 0-1, color as itself, integer as random colours per value), with unpaintable points in red when Display Group is on.
- gtests, an Xvfb GUI script with screenshots at 1920x1080, a node docs page and a params→knob audit.

**Out:**
- Primitive and vertex attributes: the SOP paints point attributes only (see Decisions).
- Painting textures: `GeoTexturePaint` (M427 - Native Geometry Texture Painting).
- A viewer toolbar for the brush: the controls live in the panel, as the SOP's do.
- Geometry submenu placement and a node icon: M655 - Geometry Submenus And Node Icons.
- Touching `USDTexturePaint*` files, `RotoPaint*` brush knobs, `SceneRaster.{h,cpp}` or `PaintMeshIndex.{h,cpp}`: M429 reads `PaintMeshIndex` and `SceneRaster::TriangulatedMesh` only.
- Rendering the painted attribute: downstream `GeoToUSD` already maps point attributes to primvars.

**Edge cases:**
- No polygon under the cursor (point clouds, curves, packed primitives): the hit falls back to the point nearest the view ray within Spray Size pixels. Surface then acts as Volume, and Nearest Point uses that point. Packed primitives are never ray hits, but their anchor points paint like any point.
- Input point count changes, or the cache was not saved: the cache is stale, so the cook replays every stroke with Recache Method. A stroke sample the method cannot place (a Primitive UV primitive that is gone, a Texture UV that matches no triangle) is skipped, and the node warns with the count.
- Recache Strokes with an unchanged count: replays anyway and replaces the cache, which is how strokes follow moved or retopologized input.
- Clear Stroke History, then Bypass Point Cache or Recache Strokes: the node warns that no strokes are stored and outputs the cache, or the input when there is no cache.
- Update Point Cache on Stroke off: Bypass Point Cache must be on, and the node warns if it is not. A new stroke with Update on turns Bypass off, as the SOP does. With Update off it leaves Bypass alone.
- An input attribute of the same name with another storage or tuple size (for example `Cd` as float1): node error naming both types. A vertex or primitive attribute of the same name is left alone, and the node warns that it shadows the painted point attribute downstream.
- Attribute Type edited on a row that has paint: the cell reverts and the node warns. Renaming a painted row moves its strokes and cache to the new name. Deleting a row keeps its strokes, which apply again if the name returns.
- Integer attributes are not blended. Paint, Add, Maximum, Minimum and Multiply apply where the stroke weight is at least 0.5. Smooth leaves them unchanged.
- Mirroring: each stroke's mirrored stencil is applied a second time, so Add and Multiply double up where the two overlap, as the SOP notes.
- Navigation wins over painting. Presets that bind a plain MMB (or Ctrl+LMB) to navigation keep it, and that operation is not reachable there. Shift+LMB and Ctrl+LMB stop selecting while a `GeoAttribPaint` panel is the paint target, as a plain LMB already does for `USDTexturePaint`.
- A `GeoAttribPaint` panel and a `USDTexturePaint` panel both open: the panel opened last is the paint target.
- Paint on Displayed Node with a displayed detail whose point count differs from the input's: no paint, and the viewport HUD says why.
- The input has never cooked when the pen goes down: the tool starts an input evaluation on a worker thread and ignores pens until it lands. It never blocks the main thread.
- Long replays or huge inputs: the cook polls abort between strokes and every 65536 points, so a new stroke or knob edit cancels it.
- Undo while the pen is down is ignored. The node disabled or its panel closed ends the open stroke and commits it.

**Assumptions:**
- `PaintMeshIndex::build` accepts `TriangulatedMesh`es with an empty `SdfPath`, and its `raycast`, `trianglesInSphere` and `visible` serve a geometry source unchanged.
- `applySceneStringEdit` (`Gui/SceneTransformTarget.h:160`) handles a stroke-history string of a few MB as one undo step without noticeable delay.
- A knob with `setHashExempt(true)` and `setEvaluateOnChange(false)` is still saved and loaded with the project.
- After M624 - Native Geometry Viewer Cutover, `ViewerInstance::evaluateGeometryInput` remains the single place where the viewer gets a geometry node's detail, so the display hook in P2.T5 covers Storm and the `natrongeo` delegates.

## Phase 429.1: Engine core

- [x] M429.P1.T1 — Triangulate a `GeoDetail` into a paint mesh index
  - files: `Engine/Nodes/Geometry/GeoPaintMesh.{h,cpp}` (new), `Tests/Scene/GeoPaintMesh_Test.cpp` (new)
  - approach: `struct GeoPaintMesh { SceneRaster::TriangulatedMesh mesh; std::vector<GeoIndex> trianglePrimitive; std::vector<std::array<GeoIndex,3>> cornerPoints; std::vector<std::array<GeoIndex,3>> cornerVertices; std::shared_ptr<PaintMeshIndex> index; std::shared_ptr<const GeoPointTree> points; GeoConnectivity pieces; std::vector<std::vector<GeoIndex>> pointNeighbours; }`. Build it with `buildGeoPaintMesh(const GeoDetail&, const std::function<bool()>& aborted, GeoPaintMesh*, std::string* error)`. `worldPoints` are the live points in dense point order, so triangle corners are point numbers. Polygons are fan-triangulated as `GeoUsdConvert` triangulates. `faceIndices` hold primitive numbers. `st` comes from `uv` of any class (vertex, then point), using the first two components. `pointNeighbours` come from polygon edges, and `pieces` from `geoPointConnectivity`. Polylines and packed primitives give no triangles. Build the index with `PaintMeshIndex::build(targets={mesh}, occluders={}, 0, error)`. This is pxr-typed, so it lives in `Engine/Nodes/Geometry`, not `Engine/Geo`. If M427 - Native Geometry Texture Painting has landed a `GeoDetail` adapter under SceneRaster by then, build `mesh` with it instead and keep the extra fields here.
  - verify: gtests. On a 2x2-quad grid, a ray down the middle hits primitive 0 with barycentrics summing to 1, `cornerPoints` name the right points, and `uv` is read at the hit. A grid plus a separate box gives two pieces. A point-only detail gives an empty mesh and a valid point tree. An abort mid-build returns false.
  - size: M
- [x] M429.P1.T2 — Stroke records and their `.ngeo` encoding
  - files: `Engine/Nodes/Geometry/GeoAttribPaintStroke.{h,cpp}` (new), `Tests/Scene/GeoAttribPaintStroke_Test.cpp` (new)
  - approach:
    - Enums: `GeoPaintOperationEnum` (PaintFG, Smooth, Erase, SampleFG, PaintBG, SampleBG), `GeoPaintModeEnum`, `GeoPaintShapeEnum`, `GeoPaintRecacheEnum`, `GeoPaintAttribTypeEnum` (Color, Float, Integer).
    - `GeoPaintSample`: camera (`SceneRaster::ExplicitCamera`), view width and height, u and v (bottom-left origin, as `USDTexturePaintInteract::penDown`), pressure, `hasHit`, hit position and normal, primitive, barycentrics, `hasUv` and uv.
    - `GeoPaintStroke`: operation (Paint or Smooth or Erase only), attribute name and type, the resolved paint value (three doubles plus an int), mode, shape, radius, spray size, opacity, soft edge, the three restrictions, visibility bias, the two pressures, the group pattern, mirror on/origin/direction, and samples.
    - Encoding: `encodeStrokes(const std::vector<GeoPaintStroke>&) -> std::string` writes one polyline primitive per stroke. Stroke fields become primitive attributes, and string fields go in string attributes. Each sample is a point, with `P` the hit position and other fields as point attributes. The result is `geoFileEncode`d and base64'd (`QByteArray::toBase64`). `decodeStrokes` reverses it, and `strokesHash` hashes the encoded bytes. Empty encodes to "".
  - verify: gtests. A round trip of three strokes (one mirrored, one without hits, one integer) is bit-exact. Corrupt text gives false with an error. The hash changes when one sample changes.
  - size: M
- [x] M429.P1.T3 — Brush stencil for every shape and restriction
  - files: `Engine/Nodes/Geometry/GeoAttribPaintBrush.{h,cpp}` (new), `Tests/Scene/GeoAttribPaintBrush_Test.cpp` (new)
  - approach:
    - Function: `void geoPaintStencil(const GeoDetail&, const GeoPaintMesh&, const GeoPaintStroke&, const GeoPaintSample&, const GeoElementMask& paintable, bool mirrored, std::vector<float>* weights)`, which takes the max into `weights` per point.
    - Size and pressure: radius = `radius * lerp(1, pressure, radiusPressure)`. Weight = `opacity * lerp(1, pressure, opacityPressure) * falloff`, where falloff is 1 inside `r * (1 - softEdge)` and smoothsteps to 0 at `r`.
    - Shapes:
      - Volume: `GeoPointTree::within` the hit.
      - Surface: flood over `pointNeighbours` from the hit triangle's corners, keeping points within `r` of the hit.
      - Screen: points that project, with the sample camera, within `spraySize` px of (u, v).
      - Fill: every paintable point, or the hit's piece with Connected Only.
      - Nearest Point: the hit triangle's corner nearest the hit.
    - Restrictions: Connected Only keeps the hit's piece. Front Face Only keeps points whose normal faces the camera as the hit normal does; normals come from `N`, else are averaged from the triangle normals. It is ignored for Surface, as the SOP says. Visible Only uses `PaintMeshIndex::visible` with `visibilityBias`.
    - Mirroring: the mirrored pass reflects the hit, normal and camera through the plane (origin, direction).
    - Point-cloud fallback (see Edge cases): `geoPaintHitFallback(detail, mesh, camera, u, v, spraySize, &sample)`.
  - verify: gtests on a 10x10 grid. Each shape touches the expected point set. Soft edge 0 gives a hard 0/1 edge, and 1 falls off smoothly. Pressure 0.5 with Radius Pressure 1 halves the radius. Two disjoint grids with Connected Only paint one. A folded grid with Front Face Only and Visible Only excludes the back. A mirrored stencil on a symmetric grid matches the reflected point set. The group mask excludes points.
  - size: L
- [x] M429.P1.T4 — Paint layers and the paint, smooth and erase operations
  - files: `Engine/Nodes/Geometry/GeoAttribPaintOps.{h,cpp}` (new), `Tests/Scene/GeoAttribPaintOps_Test.cpp` (new)
  - approach:
    - `GeoPaintLayer`: per point, a value (1 or 3 floats, or an int) and a mask. `composite(input, layer, p) = lerp(input, value, mask)`.
    - Applying a stroke: `applyStroke(GeoPaintLayer*, const input values, const std::vector<float>& weights, const GeoPaintStroke&, neighbours, abort)` applies a whole stroke's stencil once. The SOP's stencil is per stroke, not per dab.
    - Paint: target `t = blend(out, paint, mode)` per component, then `out' = lerp(out, t, w)`. Store `m' = m + w(1-m)` and `v' = (out' - input(1-m'))/m'`.
    - Erase: `m' = m(1-w)`.
    - Smooth: `t` is the mean of the neighbours' composites (`pointNeighbours`, or `GeoPointTree::within(radius)` for points without edges).
    - Integer: no blending (see Edge cases).
    - The cache detail is a `GeoDetail` with N points and, per attribute, `<name>` and `__mask_<name>` point attributes, encoded like the strokes.
  - verify: gtests with hand-computed values for each mode on float and color. Erase at w=1 restores the input exactly. Smooth flattens a spike. Integer Add at w=0.4 is a no-op and at 0.6 adds. When the input value changes after Over at w=0.5, the output follows `lerp(newInput, v, m)`. A cache round trip is exact.
  - size: M
- [x] M429.P1.T5 — Recache: place recorded samples on the current input
  - files: `Engine/Nodes/Geometry/GeoAttribPaintStroke.{h,cpp}`, `Tests/Scene/GeoAttribPaintStroke_Test.cpp`
  - approach: `bool geoPaintPlaceSample(const GeoDetail&, const GeoPaintMesh&, GeoPaintRecacheEnum, const GeoPaintSample& recorded, GeoPaintSample* placed)`.
    - Original Values: keeps the recorded hit.
    - Re-Send Rays: raycasts the recorded camera and (u, v).
    - Primitive UV: re-evaluates the recorded primitive's triangle at the recorded barycentrics. It needs the primitive to exist with the same vertex count.
    - Texture UV: finds the triangle whose `st` contains the recorded uv. Use a uniform grid over uv bounds built once per mesh and cached on `GeoPaintMesh`, then interpolate P and N.
    - Samples without a hit (Screen-shape samples) always place.
    - False means skip.
  - verify: gtests. A grid translated by (0, 1, 0) gives Original Values at the old spot, Re-Send Rays at the new surface, and Primitive UV and Texture UV at the moved point. A retopologized grid with the same uv layout gives Texture UV at the right spot and Primitive UV false.
  - size: M

## Phase 429.2: Node

- [x] M429.P2.T1 — `GeoAttribPaint` node with every control and the attribute table
  - files: `Engine/Nodes/Geometry/GeoAttribPaint.{h,cpp,reg.inc}` (new), `Tests/Scene/GeoAttribPaint_Test.cpp` (new)
  - approach:
    - Spec: mirror `GeoEdit`'s spec and knob style (`GeoEdit.h:116-131`, `GeoEdit.cpp:437-460`). Add the NodeSpec fields from Scope and every knob in Scope, with the listed script names, labels, defaults, ranges and pages. Tooltips say what each does, and none names another application.
    - Attribute list: `attribute`'s options are rebuilt from the `attributes` table in `knobChanged`. Validate the rows: unknown type, empty or duplicate names, and names that are not valid identifiers are node errors naming the row. A rename moves that attribute's strokes and cache in `strokeGeometry` and `bakedGeometry`. A type change on a painted row reverts the cell.
    - Cook: this task outputs the input with each listed attribute created at its default (color (1, 1, 1), float 0, integer 0) or kept when present, applying any cache decoded from `bakedGeometry` when its point count matches.
  - verify: gtests. Every knob exists with its default (the list from Scope, table-driven). GeoPrimitive grid → GeoAttribPaint with rows `color Cd` and `float mask` outputs point `Cd` (1, 1, 1) and `mask` 0. An existing float1 `Cd` is an error naming both types. Downstream `GeoUsdConvert` authors `primvars:mask`. Renaming a row with a cache moves it.
  - size: L
- [x] M429.P2.T2 — Stroke replay, the point cache and its controls
  - files: `Engine/Nodes/Geometry/GeoAttribPaint.{h,cpp}`, `Tests/Scene/GeoAttribPaint_Test.cpp`
  - approach:
    - Paint context: `renderGeometry` builds a `GeoPaintMesh` per input content hash, held as `std::shared_ptr<const PaintContext>` (input detail, mesh, input hash) and exposed through `getPaintContext()` for the interact.
    - Starting point: the in-memory cache LRU (8 entries keyed by point count and `strokesHash` prefix), else a matching `bakedGeometry`, else a replay of every stroke in order. A replay places samples with `geoPaintPlaceSample`, builds each stencil (with mirror) and applies it to the attribute's layer. Strokes for attributes not in the table are skipped.
    - Then `activeStroke` is applied incrementally. The stencil from earlier motions is kept in memory by stroke id and sample count, so only new samples are stamped.
    - Controls: Bypass Point Cache replays every cook. Recache Strokes forces one replay that replaces the cache. Reset All Changes, Reset Attribute and Clear Stroke History rewrite the hidden knobs as one undoable change.
    - Persistence: after a cook that produced a new committed cache, with Save Point Cache to Project on, the node queues a main-thread write of `bakedGeometry` with no undo. With it off, `bakedGeometry` is cleared.
    - Abort: polls as in Edge cases.
  - verify: gtests driving strokes through the knobs (no GUI). Two strokes on a grid give the hand-computed `Cd`. Undoing the second (resetting `strokeGeometry`) gives the first-stroke output from the LRU without replay; a counter on the replay path stays unchanged. Changing the input point count replays with a warning for skipped samples. Bypass with a translated input and Re-Send Rays follows the surface. Clear Stroke History plus Recache warns and keeps the output. Save off leaves `bakedGeometry` empty after the write, and reloading the project replays to the same values. An aborted replay returns Aborted.
  - size: L
- [x] M429.P2.T3 — Strokes File and Baked Geometry File
  - files: `Engine/Nodes/Geometry/GeoAttribPaint.{h,cpp}`, `Tests/Scene/GeoAttribPaint_Test.cpp`
  - approach:
    - Moving: Move Strokes to File writes the decoded strokes detail with `geoFileWrite` to `strokesFile`, then clears `strokeGeometry`. An empty path becomes `<project dir>/<node script name>_strokes.ngeo` and is set on the knob; an unsaved project gives an error dialog. Move Baked Geometry to File works the same way.
    - Loading: Load … from File reads the file back into the hidden knob and clears the path.
    - Cook: when a hidden knob is empty and its file knob is set, the cook reads the file. A missing or unreadable file is a node error naming it.
  - verify: gtests. Move then reload gives identical output. Load from File restores the knob. A missing file gives an error with the path.
  - size: M
- [x] M429.P2.T4 — Engine-side paint interact
  - files: `Engine/Nodes/Geometry/GeoAttribPaintInteract.{h,cpp}` (new), `Engine/Nodes/Geometry/GeoAttribPaint.{h,cpp}` (owns it), `Tests/Scene/GeoAttribPaint_Test.cpp`
  - approach:
    - API: modelled on `USDTexturePaintInteract`'s shape (`USDTexturePaintInteract.h:58-120`) but with its own API: `penDown(camera, w, h, u, v, pressure, timestamp, time, Qt::MouseButton, Qt::KeyboardModifiers, const GeoDetailConstPtr& displayed)`, `penMotion`, and `penUp(std::string* before, std::string* after)`, which returns the `strokeGeometry` texts for the caller's undo. Also `resizeBrush(double factor)` (Radius, or Spray Size for Screen) and `brushPreview(...)`, which gives the cursor's hit, normal and world or pixel radius for drawing.
    - Operation: picked from button and modifiers by the six operation knobs.
    - Hit source: the hit is tested on `getPaintContext()`, or on `displayed` with Paint on Displayed Node (point counts must match).
    - Sampling: Sample FG and Sample BG read the composite at the hit (barycentric for float and color, nearest corner for integer) and set the knob for the attribute's type, undoably.
    - Open stroke: Paint, Smooth and Erase append samples and write `activeStroke` at most once per 16 ms (a coalescing timer). `penUp` flushes the open stroke, appends it to the strokes, clears `activeStroke` and turns Bypass off per Edge cases.
    - No context: kicks a worker-thread `evaluateGeometry` of the input and returns false. Main thread only, never waits.
  - verify: gtests calling the interact with a synthetic camera over a grid. LMB paints FG, Shift+MMB smooths, and Ctrl+LMB erases per the knobs. Sample FG copies the hit's `Cd` into `fgColor`. After `penUp`, `after` decodes to one more stroke than `before`. A pen-down before any cook returns false and later succeeds. Paint on Displayed Node with a mismatched detail returns false with the message.
  - size: L
- [x] M429.P2.T5 — Attribute visualization while painting
  - files: `Engine/EffectInstance.h`, `Engine/ViewerInstance.cpp` (`evaluateGeometryInput` only, `:4301-4342`), `Engine/Nodes/Geometry/GeoAttribPaint.{h,cpp}`, `Tests/Scene/GeoAttribPaint_Test.cpp`
  - approach:
    - Hook: `virtual GeoDetailConstPtr EffectInstance::getViewerDisplayDetail(const GeoDetailConstPtr& output) const` returns `output` by default. It is cheap and any-thread.
    - Viewer: `evaluateGeometryInput` passes the evaluated detail through the hook of the node it evaluated, before `serveFrame`, and folds a `getViewerDisplayRevision()` into `sourceHash`, so toggling re-serves.
    - Node: `GeoAttribPaint::setVisualizationActive(bool)` is atomic and main-thread-set. While active, the override returns a copy whose point `Cd` shows the current Attribute (see Scope), with unpaintable points red (1, 0, 0) under Display Group. It drops vertex and primitive `Cd` so the point one shows, and memoises on output and settings.
  - verify: gtests. Inactive returns the same pointer. Active with a float `mask` gives `Cd` = (m, m, m). Integer values 1 and 2 give distinct stable colours. Display Group with group `0-4` colours the other points red. Flipping active changes the revision.
  - size: M

## Phase 429.3: Viewer GUI

- [x] M429.P3.T1 — Route viewport pens to `GeoAttribPaint`
  - files: `Gui/GeoAttribPaintTool.{h,cpp}` (new), `Gui/SceneViewport.{h,cpp}`, `Gui/ViewerTab.cpp`
  - approach:
    - Tool: a `GeoAttribPaintTool` owned by `SceneViewport` holds the target node. It builds the `ExplicitCamera` from `SceneViewportRenderer::getViewPose` as `beginPaint` does (`SceneViewport.cpp:17224-17256`), and forwards mouse and tablet events to the interact.
    - Undo: on release, it commits with `applySceneStringEdit(node, strokeGeometry, before, after, undoHistory, "Paint <attribute> on <label>")`.
    - Press handling: in `mousePressEvent`, after the navigation role is decided (`:16950-16970`), LMB or MMB with no modifier, Shift or Ctrl begins a stroke when the tool has a target. Ctrl+Shift+LMB drag and Ctrl+Shift+wheel resize the brush. Tablet events go the way `USDTexturePaint`'s go (`:17640-17655`).
    - Target: `ViewerTab` gets `setAttribPaintNodeProvider`, which returns the last-opened visible `GeoAttribPaint` panel. When both kinds of panel are open, the most recently opened wins, decided in `ViewerTab` (see Edge cases). The tool calls `setVisualizationActive` as its target changes, and passes `GeoViewerLayer::getDetail()` of the shown layer for Paint on Displayed Node.
    - Isolation: the `USDTexturePaint` paths are left as they are, with only the added branch and member in `SceneViewport`.
  - verify: covered by the P3.T3 GUI script. Also check by hand that `USDTexturePaint` painting and component picking behave as before.
  - size: L
- [x] M429.P3.T2 — Brush cursor, brush path and HUD
  - files: `Gui/GeoAttribPaintTool.{h,cpp}`, `Gui/SceneViewport.cpp` (one call in the paint-overlay pass, `:16279`)
  - approach:
    - Cursor: on hover, `GeoAttribPaintTool::drawOverlay(QPainter&, pose)` draws the brush from `brushPreview`. Volume and Surface get an ellipse, the projected circle of `radius` in the hit's tangent plane. Screen gets a `spraySize` px circle. Fill gets a crosshair. Nearest Point gets a dot on the corner. The inner core radius is dashed.
    - Path: with Show Brush Path, the open stroke's hits are a polyline.
    - HUD: a line shows the target attribute and operation. A blocked paint (count mismatch, waiting for input) gives a one-line HUD message.
    - Hover hits are computed at most once per frame.
  - verify: covered by the P3.T3 GUI script's cursor and path shots.
  - size: M
- [x] M429.P3.T3 — Xvfb GUI script for attribute painting
  - files: `Tests/gui/m429_geo_attrib_paint.py` (new)
  - approach: at 1920x1080 with one PNG per screenshot, following `m361_geo_pick.py` and `m53_usd_texture_paint.py` for driving the 3D view, and `m337_spreadsheet_geo.py` for reading point values. Set 2D and 3D knobs with `.set(x, y[, z])`.
    - (a) GeoPrimitive grid → GeoAttribPaint → Viewer, open the panel, hover [shot: cursor]. LMB-drag across the grid gives red `Cd` on the points under the path and white away from it [shot], read back from the spreadsheet.
    - (b) Ctrl+Z restores white.
    - (c) Add a `float mask` row and choose it. The view shows grey 0-1 [shot]. Shift-drag smooths. Ctrl-drag erases to 0.
    - (d) Show Brush Path draws during a drag [shot].
    - (e) With the panel closed, the view shows real `Cd`.
    - (f) Save, reopen, and `Cd` matches without replay. With Save Point Cache to Project off, the reopened values still match.
    - (g) GeoAttribPaint → GeoToUSD shows `primvars:mask` in the scene graph.
  - verify: the script passes via `build.sh --gui`.
  - size: L

## Phase 429.4: Docs and audit

- [x] M429.P4.T1 — Document `GeoAttribPaint`
  - files: `Engine/Nodes/Geometry/docs/GeoAttribPaint.md` (new)
  - approach: follow `docs/GeoEdit.md`. Cover what it paints (point attributes only), mouse and modifier operations, brush resize, every knob by page, how stored strokes and the point cache work, the four recache methods, files, and the visualization. Name no other applications.
  - verify: the docs lint target passes, and a review checks the knob names and labels against the code.
  - size: M
- [x] M429.P4.T2 — Params→knob audit
  - files: `Engine/Nodes/Geometry/GeoAttribPaint.cpp` (fixes only), `Tests/Scene/GeoAttribPaint_Test.cpp`
  - approach: walk every parameter of `.local/docs/houdini/nodes/sop/attribpaint.md` (Parameters, Brush, Attributes, Symmetry, Recache, Snapshot) against the node.
    - For each one, check that the knob exists, its script name and label match Scope, its default matches Scope and its behaviour is implemented. Check every option of the menus.
    - Mark the hidden parameters as internal.
    - Put the table in the PR description, not in the docs.
    - Fix gaps in place. Extend the defaults test in P2.T1 to any knob it missed.
  - verify: the table has no unmatched row, and `GeoAttribPaintTest` passes.
  - size: M

**Verification gate:** full ctest green on the remote gate and in PR CI (debug asserts), including `GeoPaintMeshTest`, `GeoAttribPaintStrokeTest`, `GeoAttribPaintBrushTest`, `GeoAttribPaintOpsTest` and `GeoAttribPaintTest`. `m429_geo_attrib_paint.py`, `m361_geo_pick.py`, `m376_geometry_display.py`, `m53_usd_texture_paint.py` and `m53_usd_texture_paint_overlay.py` must pass via `build.sh --gui`. Screenshots are shared with the user before sign-off. UAT happens at F11 - Texture Painting.

## Decisions

- 2026-12-01 — Brush hit-testing does not use M361 - Geometry Point Editing's point picking. `SceneViewport::pickComponents` is a Storm ID-buffer pick: it needs the GL context, returns only drawn components, and gives no hit position or barycentrics. Every shape but Screen needs a 3D hit with primitive and barycentrics. Visible Only needs occlusion rays with a bias. Replay (Re-Send Rays, Primitive UV) runs in the cook without GL. So hits come from CPU rays on the input through M315 - Direct Texel Painting's Embree `PaintMeshIndex`, which also works in gtests. M361 contributes only the group field's viewport picker, through `NodeSpec.geoGroupKnob`. (PM default)
- 2026-12-01 — Point attributes only, as the SOP ("This node can only create/edit point attributes"). The stub's "primitive or vertex where the SOP allows" resolves to none. (PM default)
- 2026-12-01 — Defaults the SOP docs do not state are PM defaults, marked † in Scope. Main ones: Shape Surface, so the first stroke does not bleed through thin geometry. FG Color red, so a first stroke on the default white `Cd` is visible. One default attribute row, `color` `Cd`. Modifier operations: Shift Smooth, Ctrl Erase. Radius 0.1, Spray Size 50 px, Soft Edge 0.5, Visibility Bias 0.01. (PM default)
- 2026-12-01 — The SOP's per-row Rename maps to editing the Attribute Name cell, because Engine has no text-input dialog. Painted data is keyed by name and moves on rename. The per-row Reset maps to one Reset Attribute button acting on the chosen attribute, because `KnobRowTable` cells cannot hold buttons. (PM default)
- 2026-12-01 — A stale or missing point cache replays the strokes automatically instead of passing the input through, as the SOP plays strokes back when the cache is not saved. Recache Strokes forces a replay when the count still matches. (PM default)
- 2026-12-01 — Strokes and the cache are stored as `.ngeo` details (base64 in hidden knobs, or the two file knobs), as the SOP stores them as geometry: one compact, lossless format shared with GeoFile and GeoFileCache. (PM default)
- 2026-12-01 — M429 touches no `USDTexturePaint*`, `RotoPaint*`, `SceneRaster` or `PaintMeshIndex` file, so it can run beside M427 - Native Geometry Texture Painting. M427 can overlap in three places. `Gui/SceneViewport.{h,cpp}`: M429 adds a separate tool branch and leaves `getPaintNode`/`beginPaint` alone. `Gui/ViewerTab.cpp`: the paint-node provider at `:1634-1650`. `Engine/ViewerInstance.cpp`: `evaluateGeometryInput`, which M427 and M624 - Native Geometry Viewer Cutover also touch. Whichever lands second rebases. M427's `GeoDetail`→`TriangulatedMesh` adapter and `GeoPaintMesh` (P1.T1) should converge on one, whichever lands first. (PM default)
- 2026-12-01 — M429 starts first, so its `GeoPaintMesh` (Engine/Nodes/Geometry) is the one triangulated GeoDetail mesh adapter; M427's GeoDetail adapter reuses it rather than adding a second (PM default).
- 2026-12-01 — The GUI gate screenshots (gate 7: cursor, Cd stroke, undo, mask paint/smooth/erase, brush path, panel closed, reopened with and without cache, USD primvar) are approved. (user, 2026-12-01)
