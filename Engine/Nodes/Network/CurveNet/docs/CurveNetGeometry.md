# CurveNetGeometry

Tolerance: none recorded.

Geometry turns the point attributes of a geometry node into curves. Name the node, and the curves follow its points over time: one curve for each component of each point, such as the x position of point 12. Use it to drive parameters from a point of animated geometry, or, through Project, to pin 2D work to it.

It has no input. Only the output is connected. The geometry node it reads is named in **Source**, not connected.

## Source

**Source** is the geometry node whose points are read, such as `GeoPrimitive1`, or `Group1.GeoPrimitive1` for a node inside a group. It cannot have an expression. With Source empty, the node makes no curves.

The node is looked for in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins. Starting the text with `app.` looks in the project only. Renaming the node, or a group around it, changes the text in Source to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. Deleting the node leaves the text as it was, and the node shows an error until a node of that name exists again.

## Points

**Group** picks the points to read, as a group pattern read at each frame: point numbers such as `0-9`, group names, or `@attribute` comparisons. Left blank, the default, it reads every point.

**Attributes** is the numeric point attributes to read, separated by spaces. The default is `P`, the point positions.

The source's geometry is evaluated at every sample frame. Points are matched across frames by number: point 12 at one frame is point 12 at the next. A point that is missing or out of the group at a frame holds its last value there, and the node warns once, naming the first such point and frame.

The progress of a long cook shows in the Progress panel, where it can be cancelled.

## Curve names

Each component of each point makes a curve named `<attribute>_<component>_<point>`, such as `P_x_12`, with the components x, y, z and w, then numbers from 4. An attribute of one component makes `<attribute>_<point>`, such as `pscale_3`. GeoCurvePoints reads the same names back onto points.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no geometry`, when Source names a node without a geometry output.
- `The group does not read at frame <frame>: <reason>`
- `The geometry has no point attribute <attribute> at frame <frame>`
- `The point attribute <attribute> is not numeric`
- `The point attribute <attribute> changes from N to M components at frame <frame>`

The warning for missing points reads `Point <n> is missing or out of the group at frame <frame> and holds its last value`, followed by how many more points do.

## Circular references

A source whose geometry depends on the curves of this node is refused with a persistent error on the node, such as geometry a GeoCurvePoints node moves with these curves. The error clears when you change Source, or once the geometry no longer depends on this node's curves. The messages are:

- "Reading the geometry of <Node> forms a cycle: it depends on this node".
- "<Node.knob.x> is driven by this network, which reads the geometry of <Node>". Outside a network, it reads "this node" instead of "this network".
- "<Node.knob.x> reads this network through curveNet(), and this network reads the geometry of <Node>".

A source whose parameters are driven by another network depends on that network, which cooks first.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it. **Export Prefix** is a node path found as Source is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
