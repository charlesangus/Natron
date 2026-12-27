# GeoUVProject

Tolerance: none recorded.

GeoUVProject writes texture coordinates by projecting the geometry onto a projection geometry placed by its transform, or through a camera.

## Handles in the 3D view

Open the node's settings panel and pick the node handle tool. The 3D view then draws the projection's frame:

- The arrows and planes write **Translate**.
- The rings write **Rotate**.
- The boxes write **Scale**.

For an orthographic projection, an outline shows the square the projection maps to texture coordinates 0 to 1, with a short stroke along Z, the axis it projects along. Each drag is one undoable step, and animated knobs get a key at the current frame. The handle is drawn only while **Transform Order** is Scale Rot Trans, the order its drags compose in. A camera projection is placed by its camera, so it draws no handle.
