# GeoPolyReduce

Tolerance: none recorded.

GeoPolyReduce lowers the number of polygons while keeping the shape. Polygons are first split into triangles, then edges are collapsed one at a time, cheapest first. A collapse's cost is how far the surface moves, measured against the planes of the triangles it replaces, plus how much the weighted attributes change. The result is the same on every run and every machine.

Surviving triangles keep their source polygon's primitive attributes and groups. Points keep their numbers where they survive; a point merged by a collapse is moved to the best position for both, and its point and vertex attributes are interpolated there. Normals are renormalized.

## Target

**Target** chooses what is counted: **Percent Polygons** or **Percent Points** keep **Percentage** of the input, **Polygon Count** or **Point Count** keep **Final Count**. Without **Keep Quads** the output is all triangles, and each triangle counts as a polygon. With it, the triangle count aimed for assumes the input's own mix of triangles and larger polygons comes back.

When the target cannot be reached, because the remaining edges are locked, lie on seams or boundaries, or would fold the surface, the node stops at the lowest count it can reach and shows an info message saying where it stopped.

With **Continue Reducing** on, the node keeps going past the target as long as each collapse moves the surface by less than **Tolerance**, as a fraction of the size of the geometry.

## Shape

**Use Normal Deviation** refuses any collapse that turns a triangle further than **Normal Deviation** degrees from its direction in the input. Collapses that would flip a triangle over are always refused.

**Use Original Positions** never moves points: each collapse keeps one of the edge's two points in place. The surface is matched less closely, but the remaining points line up with the input.

**Equalize Lengths** favours evenly sized polygons over matching the shape. Keep it small: the default barely breaks ties on flat areas.

**Keep Quads** pairs the reduced triangles back into planar, convex quads, first the ones that came from the same input polygon, then those whose primitive attributes and groups match.

## Boundaries, seams and locks

**Boundary Weight** is how strongly unshared edges keep their shape. **Lock Boundary** never moves or removes a point on an unshared edge.

A seam is an edge where the vertex attributes in **Seam Attributes** differ on either side, such as a uv seam or a hard normal edge. Seams are never crossed: a point on a seam only collapses along it, so the values on either side stay apart. **Seam Weight** is how strongly a seam keeps its shape. The default, `* ^N`, makes every vertex attribute but N a seam attribute; vertex attributes left out are averaged at each point.

**Lock Points** and **Lock Edges** name points and edges that never move or go away: a point group pattern, and an edge pattern such as `p3-4-5` or an edge group. **Soft Points** and **Soft Edges** only resist moving, by **Soft Point Weight** and **Soft Edge Weight**.

Points shared with polygons outside **Group**, and points on edges shared by more than two polygons, are kept where they are.

## Attributes

**Use UV**, **Use N** and **Use Cd** add the change in uv, N and Cd to a collapse's cost, scaled by **UV Weight**, **N Weight** and **Cd Weight**: more polygons are kept where the attribute varies. **Attributes** names further numeric point or vertex attributes, as names separated by spaces with `*` and `?` wildcards and `^` to leave one out, weighted by **Attribute Weight**.

**Retain Attribute** names a numeric point or vertex attribute whose first component marks where to keep more polygons; **Retain Weight** scales it. An attribute that is missing or not numeric is ignored, with an info message.

## Rest input

Connect the undeformed geometry to the **Rest** input when the Source is deformed over time. The rest positions, matched to the Source's by point number, stand in for the Source's in everything the reduction measures: how polygons are split into triangles, the cost of each collapse, the fold and **Normal Deviation** checks and **Keep Quads** pairing. The Source's own positions are only what gets written: a merged point lands at the Source position found at the same place along the collapsed edge. The same collapses happen on every frame, so the topology does not change as the Source moves. The rest geometry must have the Source's point count; otherwise the node fails with an error giving both counts.

## View input

Connect geometry to the **View** input to keep more detail where it is seen from. Its points are view points; its curves count as view points anywhere along them, and its polygons anywhere along their edges, which also covers anywhere inside a closed surface. Facing is measured on the Source's positions, the space the view geometry lives in, and hidden polygons are not detected: a polygon turned toward a view point counts as seen even behind another.

**Silhouette Weight** is how strongly the outline is kept: points on an edge where a triangle turned toward a view point meets one turned away from it. **Front Facing Weight** is how strongly the polygons turned toward a view point are kept. Both act only when the View input is connected.

Weights have no fixed range: raise one until it has the effect you want.
