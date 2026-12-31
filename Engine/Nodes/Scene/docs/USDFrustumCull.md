# USDFrustumCull

Tolerance: none recorded.

USDFrustumCull hides the instances of point instancers that a camera does not see. It adds their ids to each instancer's `invisibleIds`, so renderers skip them while the instancer, its prototypes and its other attributes stay as they are. Ids already in `invisibleIds` stay there.

**Point Instancers** (`pointInstancers`) is a prim pattern naming the instancers to cull. Matched prims that are not point instancers are left alone; when nothing matches, the scene passes through unchanged with a warning. A blank pattern passes the scene through.

The camera is in the same scene: **Camera Path** (`cameraPath`) names its prim, and when empty the scene's first camera is used. When the scene has no camera, or none at the path, the node fails. The frame is the camera's aperture conformed to the project's default format, filling it.

Each instance is tested at its position, `positions` moved by the instancer's world transform. Its id is the matching entry of `ids` when the instancer has as many ids as positions, else its index.

## The frustum

- **Padding** (`padding`, default 0) widens the frame by that fraction of its size, half on each side: 0.1 keeps what is up to 5% outside each edge.
- **Back Offset** (`backOffset`, default 0) moves the frustum's apex back behind the camera by that distance, so instances just beside or behind the lens, which can still cast shadows or show in reflections, are kept.

Everything behind the apex is culled. Orthographic cameras cull to the box their aperture spans.

## Distance

**Limit Distance** (`limitDistance`) also culls by distance from the camera itself, not from the backed-off apex:

- None (the default): only the frustum's sides cull.
- Distance: everything farther than **Max Distance** (`maxDistance`, default 1000) is culled.
- Falloff: from **Min Distance** (`minDistance`, default 1000) to Max Distance a growing share is culled, none at Min and all at Max, thinning the far field. Which instances go depends only on their positions, so a still instance does not flicker from frame to frame. With Max Distance at or below Min Distance, everything beyond Min Distance is culled.

## Over time

When neither the camera, the instancer (its transform, positions, ids or invisible ids) nor an animated control changes over time, `invisibleIds` is authored once, as a default. Otherwise it is authored as a time sample at every frame of the project's frame range.

## Motion blur

Each frame is tested once, at the frame itself. Positions across the shutter are not taken into account, so an instance that moves into view during the shutter can be culled; raise Padding to keep it.
