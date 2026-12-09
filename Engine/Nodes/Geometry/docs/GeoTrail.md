# GeoTrail

Tolerance: none recorded.

GeoTrail computes point velocities from the input at neighbouring frames, keeps copies of the input at earlier frames as a trail, or joins each point's earlier positions into a polyline.

## Result Type

- **Preserve Original** outputs the current frame's geometry merged with **Trail Length** copies of the input at earlier frames, **Trail Increment** frames apart. Every point gets an integer `trailframe` attribute numbering its copy: 0 for the current frame, 1 for the frame before it, and so on. A trail length of 3 outputs four times as many points.
- **Connect as Polylines** outputs one polyline per point of the current frame through its positions at the trail frames, oldest first. The input's primitives are not kept, and points no polyline uses are removed.
- **Connect as Mesh** arranges the points as a grid, one row per trail frame (oldest first) and one column per point of the current frame, and joins it as **Connectivity** says. Like Connect as Polylines it drops the input's primitives and removes the points nothing uses.
- **Compute Velocity** outputs the current frame's geometry with a velocity point attribute.

## Connectivity and Close Rows

A row is one frame's points in point order; a column is one point's positions over the frames. With **Trail Length** L and N points the grid has L + 1 rows.

- **Rows** outputs one polyline per row, **Columns** one per column (what Connect as Polylines makes), and **Rows and Columns** both.
- **Quads** outputs one quadrilateral per cell between neighbouring points and frames, N - 1 by L of them; **Triangles** outputs two triangles per cell.
- **Close Rows** also joins each row's last point to its first: a row polyline returns to its start and the meshes gain a cell per frame step, N by L. It applies to rows of at least three points and does nothing with Columns.

Cells and lines skip points without a match.

## Cache

**Cache Size** is how many input frames the node keeps prepared work for between renders (point positions, normals and the geometry without its primitives), so stepping to the next frame prepares only the frames it has not seen. When more frames than that are needed the ones farthest from the current frame are dropped first; 0 keeps none. A kept frame is only used while the input still gives the same geometry for it, so it can never show stale data. **Reset Cache** drops every kept frame.

**Evaluate Within Frame Range** never reads the input outside the project frame range: frames before its start read the start and frames after its end read the end. The current frame is always read as it is.

## Velocity

The velocity is the change in position between two frames, divided by the frames between them and multiplied by the project frame rate, so it is in units per second. Changing the project frame rate recomputes the node. **Velocity Scale** multiplies it.

**Velocity Approximation** picks the frames: **Backward Difference** uses the previous and current frames, **Central Difference** the previous and next frames, and **Forward Difference** the current and next frames.

**Velocity Attribute** names the vector point attribute the velocity is written to; it defaults to `v`, which motion blur reads once the geometry is in a scene, where it becomes the prim's velocities.

**Compute Acceleration** also writes the acceleration, in units per second squared, to **Acceleration Attribute**. It is only non-zero with Central Difference. The default, `accel`, becomes the prim's accelerations in a scene, which bend the motion blur along the velocity. They only affect the blur together with velocities, so the **Velocity Attribute** must stay `v`.

**Compute Angular Velocity** also writes `w`, the rotation per second turning each point's `N` from one frame to the other, as its axis scaled by the angle in radians. Without an `N` point attribute it is zero and the node warns.

## Matching points

With **Match by Attribute** on and the current frame carrying the integer or string point attribute **Attribute to Match** (`id` by default), points are paired across frames by that attribute. Otherwise they are paired by point number.

Points without a match at a frame they need get a zero velocity, or a gap in their polyline, and the node warns with how many there are. When points are paired by point number and the point count changes between frames, the node warns that the pairing may be wrong.
