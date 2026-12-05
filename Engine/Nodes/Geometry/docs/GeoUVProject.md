# GeoUVProject

Tolerance: none recorded.

GeoUVProject writes texture coordinates by projecting the geometry onto a plane or through a camera.

## Handles in the 3D view

For a planar projection, open the node's settings panel and pick the node handle tool. The 3D view then draws the projection's frame:

- The arrows and planes write **Translate**.
- The rings write **Rotate**.
- The boxes write **Scale**.

An outline shows the square the projection maps to texture coordinates 0 to 1 when **Fit To Bounds** is off, with a short stroke along the projection axis. Each drag is one undoable step, and animated knobs get a key at the current frame. A camera projection is placed by its camera, so it draws no handle.
