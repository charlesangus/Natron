# CurveNetCamera

Tolerance: none recorded.

Camera turns a scene camera into curves. Name a scene node, pick one of its cameras, and the curves follow the camera over time: its position, rotation and scale in world space, its lens and its clipping range. Use it to drive 2D work from a 3D camera, or to read a camera that comes from a file.

It has no input. Only the output is connected. The scene node it reads is named in **Source**, not connected.

## Source

**Source** is the scene node whose camera is read, such as `USDCamera1`, or `Group1.USDCamera1` for a node inside a group. Any node with a scene output will do, such as a camera node, a merge of scenes or a node reading a USD file. It cannot have an expression. With Source empty, the node makes no curves.

The node is looked for in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins. Starting the text with `app.` looks in the project only. Renaming the node, or a group around it, changes the text in Source to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. Deleting the node leaves the text as it was, and the node shows an error until a node of that name exists again.

**Camera** is the camera of the source's scene to read, by prim path. The menu lists the cameras of the scene, and is filled again when the scene changes. Until one is picked, the first camera of the scene is read.

**Rotate Order** is the order the rotate curves are applied in: XYZ (the default), XZY, YXZ, YZX, ZXY or ZYX. The rotations are unwrapped from one sample to the next, so they never jump by a full turn.

## What is read

The source's scene is evaluated at every sample frame, so the camera's parent transforms, its animation and cameras read from files are all included. The transform is the camera's world transform, split into a translation, a rotation in degrees in Rotate Order, and a scale; a mirrored camera reads as a negative X scale. The lens values are in millimetres and the clipping range in scene units.

The progress of a long cook shows in the Progress panel, where it can be cancelled.

## Curve names

`translate_x`, `translate_y`, `translate_z`, `rotate_x`, `rotate_y`, `rotate_z`, `scale_x`, `scale_y`, `scale_z`, `focalLength`, `horizontalAperture`, `verticalAperture`, `horizontalApertureOffset`, `verticalApertureOffset`, `near` and `far`.

The names are those of a camera node's parameters, so an Export By Name onto another camera node drives it to match.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no scene`, when Source names a node without a scene output.
- `The camera does not read at frame <frame>: <reason>`, such as when the scene has no camera.
- `The transform of <camera> is singular at frame <frame>.`

## Circular references

A source whose scene depends on the curves of this node is refused with a persistent error on the node. The error clears when you change Source, or once the scene no longer depends on this node's curves. The messages are:

- "Reading the camera of <Node> forms a cycle: it depends on this node".
- "<Node.knob.x> is driven by this network, which reads the camera of <Node>". Outside a network, it reads "this node" instead of "this network".
- "<Node.knob.x> reads this network through curveNet(), and this network reads the camera of <Node>".

A source whose parameters are driven by another network depends on that network, which cooks first.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it. **Export Prefix** is a node path found as Source is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
