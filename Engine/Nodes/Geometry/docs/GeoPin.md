# GeoPin

Tolerance: none recorded.

GeoPin aligns a piece of geometry to a plate. Pins are points on the surface, each keyed per frame to the plate position where that point sits. A solve finds the transform that brings the pins there, seen through the camera, and keys it at that frame. Between keyed frames the transform interpolates like any animated knob.

## Inputs

- **Source**: native geometry, or a USD scene. With a scene, **Prim Path** names the mesh to pin.
- **Camera**: a USD scene holding the shot camera. **Camera Path** picks the camera; empty uses the scene's first camera. Without a camera the node is in error.
- **Plate**: optional. Its format sets the pixel grid pin positions are measured in. Without it, the project format is used.

## Pins

A pin sits anywhere on a polygon: it is stored as the primitive's number and a position within it. It follows the surface when the Source deforms. Each pin holds its plate position per keyed frame, in format pixels from the bottom-left corner, y up. The format's width spans the camera's horizontal aperture.

When the Source loses the primitive a pin sits on, the node warns, and the next solve removes the pin. A pin behind the camera at a frame is left out of that frame's solve, and the solve reports it.

## Solving

What a solve can find grows with the pins keyed at the frame:

- One pin moves the geometry across the view, keeping its distance from the camera.
- Two pins add the turn about the view axis and the distance.
- Three or more give the full rotation and position.

With **Solve Scale** on and three or more pins, **Uniform Scale** is solved instead of the distance. Through a fixed camera, a larger object further away looks the same as a smaller one nearer, so only one of the two can be found. The current transform guides a solve where the pins leave it free.

- **Solve Frame** solves the current frame from the pins keyed there.
- **Solve Keyed Frames** solves every frame a pin is keyed at, in order, each starting from the transform the earlier ones left.
- **Clear Pins** removes every pin; the transform keeps its keys.
- **Remove Key** removes the transform's key and the pins' keys at the current frame.

Solves key **Translate** and **Rotate**, and **Uniform Scale** when **Solve Scale** is on. **Scale** and **Pivot** are never solved: **Scale** applies to the surface before the solved pose, and rotation is about **Pivot**.

**Mode** chooses what a solve moves. Only **Geometry** is available: the geometry moves through a fixed camera.

## Output

Native geometry is transformed as GeoTransform transforms it, with the same knobs. A USD scene gets a transform op appended to the prim's own ops, named after the node, so the prim moves in its own space. A solve on a scene works in that space too, and fails when the prim's transform in the scene (its own ops and its parents') shears or scales unevenly.
