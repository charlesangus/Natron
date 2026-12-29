# CurveNetProject

Tolerance: none recorded.

Project turns 3D points into 2D screen positions through a scene camera. Each set of three curves `<name>_x`, `<name>_y` and `<name>_z`, a point in world space, becomes the curves `<name>_x` and `<name>_y`, where the camera sees that point on the project format, and `<name>_depth`, how far in front of the camera it is. Use it to pin 2D work, such as a shape's points or a Transform, to a point of a 3D scene.

The **in** input takes the 3D points as curves, such as those of a Geometry node or of a Fetch Knob reading a 3D position. The camera is named in **Source**, not connected.

## Controls

**Source** is the scene node whose camera projects the points, such as `USDCamera1`, or `Group1.USDCamera1` for a node inside a group. It is found as a Camera node finds its source: beside this node first, then in each group around it, or in the project only when it starts with `app.`. Renaming the node, or a group around it, changes the text to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. It cannot have an expression.

**Camera** is the camera of the source's scene to project through, by prim path. Until one is picked, the first camera of the scene is used.

**Fit Mode** chooses how the camera's aperture is fitted to the project format when their shapes differ:

- Fill: the aperture is cropped to the format.
- Horizontal: the aperture keeps its width.
- Vertical: the aperture keeps its height.
- Expand (the default): the aperture grows until all of it is seen. This is how the viewer shows the scene through a camera, so the default places the points where the viewer draws them over the scene.

**Scope** picks the curves to project by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve. A curve in Scope ending in `_x` is projected with the curves of the same name ending in `_y` and `_z`. Curves that are not part of such a triple pass through.

## How the value is worked out

At each sample of a point, the camera is read at the sample's frame, so an animated camera moves the projected points. The point is projected onto the project's format, and the result is in canonical coordinates, the space of shape points and of Image Sample's pixel. The depth is the distance of the point from the camera along its viewing direction, in scene units.

A point behind the camera has no screen position. Those samples hold the nearest position in front of the camera, and the node warns: `<name> is behind the camera at N of its M samples, which hold the nearest position in front of it`.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no scene`, when Source names a node without a scene output.
- `The camera does not read at frame <frame>: <reason>`

A source whose scene depends on the curves of this node is refused as a cycle, with the same messages as the Camera node.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
