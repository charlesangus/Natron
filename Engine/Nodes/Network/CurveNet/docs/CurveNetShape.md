# CurveNetShape

Tolerance: none recorded.

Shape turns the shapes of a Roto, RotoPaint or SplineWarp node into curves. Name the node, and the curves follow its shapes over time: the positions of their control points, their tangent handles and their feather points, and their centres. Use it to drive parameters from a rotoscoped shape, or, through an Export onto another shape's points, to make one shape follow another.

It has no input. Only the output is connected. The node it reads is named in **Source**, not connected. The shapes are read from their keyframes, never rendered.

## Source

**Source** is the Roto, RotoPaint or SplineWarp node to read, such as `Roto1`, or `Group1.Roto1` for a node inside a group. It cannot have an expression. With Source empty, the node makes no curves.

The node is looked for in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins. Starting the text with `app.` looks in the project only. Renaming the node, or a group around it, changes the text in Source to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. Deleting the node leaves the text as it was, and the node shows an error until a node of that name exists again.

**Shapes** picks the shapes to read by script name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` reads every shape. `Bezier*` reads every shape whose name starts with Bezier. Shapes inside layers are matched by their own names.

## What is read

**Points** (on by default) makes the position of each control point. **Tangents** (off by default) makes the positions of the left and right tangent handles of each control point. **Feather** (off by default) makes the position of each feather point; SplineWarp shapes have no feather, so it makes none for them. **Center** (off by default) makes the centre of each shape, the mean of its control points.

**Space** chooses where the positions are:

- Local (the default): the points as they are keyed, before any transform.
- Transformed: with the shape's own transform, its layers' and its node's applied, where the viewer draws the shape.

Positions are canonical project-format coordinates, the space of the shape's own points. A point linked to a track reads as the track does. A point driven by an export reads as the export drives it.

## Curve names

Each shape's curves start with its script name, and points are counted from 0:

- `<shape>_p<i>_x` and `<shape>_p<i>_y` for control point i.
- `<shape>_lt<i>_x`, `<shape>_lt<i>_y`, `<shape>_rt<i>_x` and `<shape>_rt<i>_y` for its left and right tangent handles.
- `<shape>_f<i>_x` and `<shape>_f<i>_y` for its feather point.
- `<shape>_center_x` and `<shape>_center_y` for the centre.

An Export onto a shape's `points` or `featherPoints` pairs By Name the curves named for that shape, so the curves of one shape drive another after a Rename gives them its name, or with Match set to In Order. See the Export node.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no shapes`, when Source names a node that is not a Roto, RotoPaint or SplineWarp node.
- `There is no shape named <shape> in <Node>`, when a shape is deleted while the curves cook.

## Circular references

A source whose shapes depend on the curves of this node is refused with a persistent error on the node, such as a shape this network's export drives. The error clears when you change Source, or once the shapes no longer depend on this node's curves. The messages are:

- "Reading the shapes of <Node> forms a cycle: they depend on this node".
- "<Node.knob.x> is driven by this network, which reads the shapes of <Node>". Outside a network, it reads "this node" instead of "this network".
- "<Node.knob.x> reads this network through curveNet(), and this network reads the shapes of <Node>".

A source whose shapes are driven by another network depends on that network, which cooks first.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it. **Export Prefix** is a node path found as Source is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
