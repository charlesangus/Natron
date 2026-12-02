# USDGeoModify

Tolerance: none recorded.

USDGeoModify edits prims of its Scene input with geometry nodes. **Primitives** names the prims to edit. Inside the node, they arrive as geometry, you change them with any geometry nodes, and the result goes back onto the scene as overs at the prims' original paths. Each edited prim keeps its place in the hierarchy, its parents' transforms, its material binding and every property the edit did not touch.

Create the node with prims selected in the 3D view or the Scene Graph panel to fill **Primitives** with them. Shift-double-click the node, or click the enter-group button in its panel, to go inside.

## Inside

The node holds four fixed nodes:

- **Scene**: the node's Scene input.
- **Input**: a USDToGeo reading the prims **Primitives** names. Each primitive remembers the prim it was read from.
- **Output**: a GeoToUSD writing the geometry of whatever feeds it as overs on the Scene input. It is fixed to **Other Primitives** Overlay with **Adjust Transforms For Input Hierarchy** on and **Load As Reference** off; those controls are greyed out inside.
- **GroupOutput**: the node's output.

Put geometry nodes between **Input** and **Output**. With nothing between them, the output equals the input.

## Where the geometry goes

- Geometry read from a prim goes back onto that prim.
- Geometry whose prim was deleted inside leaves the prim with nothing to show. With **Deactivate Removed Primitives** on, the prim is deactivated. Off, it is left as it is.
- New geometry with a relative path, or with none, made from an edited prim (scattered points, say, which remember their source prim but not its path) goes beside that prim, under its parent. A path that collides with an existing prim gets a number added, `_0`, `_1`.
- Geometry with no source prim (a new primitive, say) goes under **Path Prefix**.
- Absolute paths are used as they are written.
- A prim beneath an instance (an instance proxy) is read through the instance's prototype, where no override can land. With **Unpack To Polygons** off, moving it moves the outermost instance it is read through, which is not itself beneath another instance. Every edited proxy of that instance must put the instance in the same place; when they disagree (one moved, another not, say), the instance is left as it is and the node warns, listing them. Any other edit of a proxy, such as of its points, leaves its instance as it is with a warning. With **Unpack To Polygons** on, every proxy read is listed in that warning, even when nothing inside changed it.
- A primvar, normal or width that was constant on its prim stays constant when its value is still the same across the prim's elements, with that prim's own value.
- Per-face materials that still match the prim's bindings write no binding. Changed ones reuse the prim's `materialBind` GeomSubsets by material, and the subsets no material uses any more are emptied.

## Controls

- **Primitives**: the prims to edit, as a pattern of absolute prim paths separated by spaces. Names may use `*` and `?`. When it matches nothing, the output is the input and the node says so.
- **Unpack To Polygons** (off): off, each prim arrives as one packed primitive, so moving its points moves the whole prim and writes its transform. On, its meshes, curves and points arrive as editable polygons, curves and points.
- **Import Primvars** (`*`): with **Unpack To Polygons** on, the primvars read onto the geometry as attributes, as globs over their USD names separated by spaces. A glob starting with `^` removes what it matches. `displayColor` becomes `Cd`.
- **Promote Constants** (Primitive If Different): with **Unpack To Polygons** on, where constant primvars, and constant normals, widths and custom attributes, go. **Primitive If Different** makes a detail attribute when every prim read holds the same value, and otherwise a primitive attribute with each prim's value. **Primitive**, **Point** and **Vertex** copy each prim's value onto its primitives, points or vertices. **Detail** makes a detail attribute, where the last prim read wins when prims differ.
- **Import Attributes** (empty): with **Unpack To Polygons** on, the custom attributes read besides the primvars, as globs over their names.
- **Time Sample** (Animated): **Animated** reads the prims at the frame being rendered. **Static** reads them at **Import Frame**, so the geometry is the same at every frame.
- **Import Frame** (1): with **Time Sample** set to Static, the frame the prims are read at.
- **Apply Inverse USD Transform** (on): with **Unpack To Polygons** on, the points are brought into each prim's own space, so writing them back does not apply the prim's transform twice.
- **Topology Attributes** (Animated): how the face counts and indices are written. **Animated** writes them at each frame, **Static** once, and **None** not at all. With **None**, an edit that changes the topology leaves counts that no longer match the points, and the node warns.
- **Deactivate Removed Primitives** (on): deactivates the prims whose geometry was deleted inside.
- **Path Prefix**: where geometry with no source prim goes. It defaults to `/` followed by the node's name, and follows the node when it is renamed. A value set by hand stays.
- **Show Stage In Geometry** (on): while a node inside is viewed, the rest of the input scene is shown around it as context.

## Messages

The node lists the prims it deactivated. The inner **Output** node's warnings (a topology mismatch, say) show on the node too.
