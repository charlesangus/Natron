# GeoFrustumCull

Tolerance: none recorded.

GeoFrustumCull removes or hides what a camera does not see. The camera comes from the scene on the **Camera** input; **Camera Path** (`cameraPath`) names its prim, and when empty the scene's first camera is used. The camera is read at the current frame, so an animated camera culls differently on each frame. Without a Camera input, or when the scene has no camera, the node fails and nothing is culled. See [Scattering](Scattering.md) for a whole scattering setup.

The frame is the camera's aperture conformed to the project's default format, filling it.

## What gets culled

**Group** (`group`) and **Group Type** (`groupType`) limit the test to some points or primitives; in Points mode, any primitive that uses a culled point is removed with it, even when it is outside the group. A blank group tests everything.

**Method** (`method`) says what happens to what is outside the view:

- Points (the default): the points outside are deleted, with every primitive using one of them.
- Primitives: each packed primitive whose anchor point is outside gets its `viewportlod` attribute set to `hidden`. It stays in the geometry, so the primitive count does not change, and a primitive inside keeps whatever `viewportlod` it had. Plain polygons and other primitives that are not packed cannot be hidden this way and stay visible; the node says so in its status when the group holds any.

## The frustum

- **Padding** (`padding`, default 0) widens the frame by that fraction of its size, half on each side: 0.1 keeps what is up to 5% outside each edge.
- **Back Offset** (`backOffset`, default 1) moves the frustum's apex back behind the camera by that distance, so what is just beside or behind the lens, which can still cast shadows or show in reflections, is kept.

Everything behind the apex is culled. Orthographic cameras cull to the box their aperture spans.

## Distance

**Limit Distance** (`limitDistance`) also culls by distance from the camera itself, not from the backed-off apex:

- None (the default): only the frustum's sides cull.
- Distance: everything farther than **Max Distance** (`maxDistance`, default 1000) is culled.
- Falloff: from **Min Distance** (`minDistance`, default 100) to Max Distance a growing share is culled, none at Min and all at Max, thinning the far field. Which points go depends only on their positions, so a still point does not flicker from frame to frame. With Max Distance at or below Min Distance, everything beyond Min Distance is culled.

## Motion blur

The test is made once, at the current frame. Positions across the shutter are not taken into account, so something that moves into view during the shutter can be culled; raise Padding to keep it.
