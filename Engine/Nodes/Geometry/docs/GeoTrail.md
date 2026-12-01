# GeoTrail

Tolerance: none recorded.

GeoTrail computes point velocities from the input at neighbouring frames, keeps copies of the input at earlier frames as a trail, or joins each point's earlier positions into a polyline.

## Result Type

- **Preserve Original** outputs the current frame's geometry merged with **Trail Length** copies of the input at earlier frames, **Trail Increment** frames apart. Every point gets an integer `trailframe` attribute numbering its copy: 0 for the current frame, 1 for the frame before it, and so on. A trail length of 3 outputs four times as many points.
- **Connect as Polylines** outputs one polyline per point of the current frame through its positions at the trail frames, oldest first. The input's primitives are not kept, and points no polyline uses are removed.
- **Compute Velocity** outputs the current frame's geometry with a velocity point attribute.

**Evaluate Within Frame Range** never reads the input outside the project frame range: frames before its start read the start and frames after its end read the end. The current frame is always read as it is.

## Velocity

The velocity is the change in position between two frames, divided by the frames between them and multiplied by the project frame rate, so it is in units per second. **Velocity Scale** multiplies it.

**Velocity Approximation** picks the frames: **Backward Difference** uses the previous and current frames, **Central Difference** the previous and next frames, and **Forward Difference** the current and next frames.

**Velocity Attribute** names the vector point attribute the velocity is written to; it defaults to `v`, which motion blur reads once the geometry is in a scene, where it becomes the prim's velocities.

**Compute Acceleration** also writes the acceleration, in units per second squared, to **Acceleration Attribute**. It is only non-zero with Central Difference.

**Compute Angular Velocity** also writes `w`, the rotation per second turning each point's `N` from one frame to the other, as its axis scaled by the angle in radians. Without an `N` point attribute it is zero and the node warns.

## Matching points

With **Match by Attribute** on and the current frame carrying the integer or string point attribute **Attribute to Match** (`id` by default), points are paired across frames by that attribute. Otherwise they are paired by point number.

Points without a match at a frame they need get a zero velocity, or a gap in their polyline, and the node warns with how many there are. When points are paired by point number and the point count changes between frames, the node warns that the pairing may be wrong.
