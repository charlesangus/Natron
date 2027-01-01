# GeoCurvePoints

Tolerance: none recorded.

GeoCurvePoints sets a point attribute of its input from the curves of a curve network. The curve `P_x_12` sets the x position of point 12 at every frame, so curves made by a Geometry node, changed by curve nodes, and read back here move the points. It is the reverse of the Geometry curve node, which makes curves of the same names.

The **Source** input takes the geometry whose points are set. The network is named in **Curves**, not connected.

## Curves

**Curves** names the curve node whose curves set the points: `Net1` for the Output of the curve network Net1, or `Net1/Geometry1` for the node Geometry1 inside it. The network is looked for in the group that holds this node first, then in each group around it up to the project; `app.` in front looks in the project only. Renaming the network, a group around it or the curve node changes the text to match. Pasting or duplicating this node together with the network makes the copy name the pasted network. Deleting them leaves the text as it was, and the node shows an error until they exist again. Left empty, the default, the input passes through.

The curves are read from the network's last cook. An edit inside the network renders this node again once the new cook is done, not before. Before the first cook is done, a render waits for it.

A network that reads this node, directly or through what it drives, is refused as a cycle, with an error on this node:

- "Reading <Node> forms a cycle: its curves depend on this node".
- "Reading <Node> forms a cycle: <Node.knob> is driven by its network and reads this node".
- "Reading <Node> forms a cycle: <Node.knob> reads its network through curveNet() and this node".

## Attribute

**Attribute** is the point attribute to set. The default is `P`, the point positions. The curve `<attribute>_<component>_<point>`, such as `P_x_12`, sets that component of that point at the frame rendered, with the components x, y, z and w, then numbers from 4. The curve `<attribute>_<point>`, such as `pscale_3`, sets an attribute of one component. Other curves are ignored.

Points and components without a curve keep their values, as do curves naming a point the input does not have. An attribute the input does not have is made, of float storage and with as many components as the curves name.

## Errors

- `Curves takes "<network>" or "<network>/<node>", not "<text>"`
- `There is no curve network named <network>`
- `<network> has no curve node named <node>`
- `<network> has no Output node`
- `<Node> failed to cook: <reason>`
- `The point attribute <attribute> is not numeric`
- `The point attribute <attribute> cannot be written`
