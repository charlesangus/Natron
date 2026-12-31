# CurveNetExport

Tolerance: none recorded.

Export gives parameters elsewhere in the project the values of the curves connected to it. With **Export Mode** at Replace, a driven parameter takes the curve's value at every frame, in place of its keyframes and expression. It keeps them: they come back when the export stops. At Add, the curve is added to the parameter's own value, keyframes and expression, which keep their effect and can still be edited.

Its input is passed through unchanged, so other nodes can read the same curves below it.

## Knobs

**In** is the input whose curves are exported.

**Active** turns the export on, the default. Off, every target takes its own values again.

**Export Mode** says how the curves drive the targets:

- Replace (the default): each target takes its curve's value in place of its own.
- Add: each target takes its own value plus its curve's value, so a curve of zeros leaves it as it is. For a point of a shape, the curve is added to the point's own position, and a feather point that is not driven itself moves by the same amount as its driven control point.

Curve nodes with a Curve page have **Export Mode** there too, beside **Export**, with the same two choices.

Following motion vectors in Roto, RotoPaint or SplineWarp drives shapes this way. The first follow on a node makes a Curve Network named after it, such as `Roto1FollowLayer`, holding a Keyed Curves node per followed shape. Two Exports, both matching In Order, read it: one in Add mode adds the followed offsets to the shape's points, feather points and translate, and one in Replace mode gives the shape's `extraMatrix` the matrix the Affine and Perspective models fit. The node's Follow Layer Enabled turns the shape's Exports off and on; Clear Follow Layer and Bake Follow Layer remove the Keyed curves, Bake after keying the shape's own values with what it showed.

**Targets** is a list of paths separated by spaces, written as for Fetch Knob: `Node.knob` for every dimension of a parameter, `Node.knob.x` for one, `Group.Node.knob.x` for a node in a group, and `app.` in front to look in the project only. The parameter part may hold `*` and `?`, as in `Transform1.s*`. A node path is looked up in the group that holds this node first, then in each group around it up to the project. Renaming a node, a group around it or the parameter changes the text to match. Pasting or duplicating this node together with a node it names makes the copy name the pasted node, and a path through a pasted group names the pasted group; a path naming a node left out of the paste is kept. Group From Selection or ungrouping of a node it names changes the path to reach the node in its new group. Deleting a node it names leaves the path as it was and lists it in an error; a node later made, pasted or put back under that name is driven with no edit. Targets cannot have an expression.

The parameters of a shape, a layer or a track are written as for Fetch Knob, such as `Roto1.Bezier1.translate` or `Tracker1.track1.centerPoint`. `Roto1.Bezier1.points` drives the control points of a shape, as the dimensions `p0_x`, `p0_y`, `p1_x` and so on, and `Roto1.Bezier1.featherPoints` its feather points; `Roto1.Bezier1.points.p2_y` drives one of them. A feather point that is not driven itself moves with its driven control point, as dragging the point in the viewer carries it: it keeps its keyed offset from the point's keyed position, on each of x and y the point is driven on. Driving a feather point's x or y sets that one directly instead. The points are driven by their place in the shape: after points are added or removed, the export drives the points now at those places, and a point with no curve is left alone and listed in the warning. A point driven in Replace mode is drawn locked in the viewer and cannot be dragged. A point driven in Add mode is drawn in the driven colour but can be dragged: the drag keys the point's own position, the dragged position less the curve's value at that frame, so the point lands where it was dropped. Exporting to a track's center moves what the Tracker's transform follows; the Tracker refuses to track a driven track.

**Curves** is a name pattern selecting the curves of the input to export. It is `*`, every curve, unless you change it.

**Match** pairs the curves with the target dimensions:

- By Name (the default): each dimension takes the curve named as Fetch Knob names it, such as `size` or `translate_x`, and each point of a shape the curve the Shape node names after it, such as `Bezier1_p0_x`. A dimension with no such curve among those Curves selects is left alone and listed in a warning. A selected curve named for a point a whole shape target does not have, such as `Bezier1_p5_x` for a shape of four points, is listed in a warning too.
- In Order: the first dimension takes the first curve, and so on. The number of curves must match the number of dimensions.

## Driven parameters

Editing a parameter driven in Replace mode is refused while it is driven. A parameter driven in Add mode can be edited and keyed: what is typed is the value shown, and the parameter stores it less the curve's value at that frame. Renders wait for the export's curves before reading a driven value, so a frame never shows the parameter's own animation in their place. When the curves fail to compute, the render stops with the network's error.

## Conflicts

When two exports drive the same dimension, the one later in board order wins, and both show a warning:

- `<Node.knob.x> is also exported by <Export>; this export is later in board order and wins`
- `<Node.knob.x> is also exported by <Export>, which is later in board order and wins`

## Cycles

An export cannot drive anything its own network depends on. Such a target is refused with an error and left alone:

- `Cannot export to <Node.knob.x>: it is inside the network that exports it`
- `Exporting to <Node.knob.x> forms a cycle: it depends on <Node.knob>, which is inside the exporting network`
- `Exporting to <Node.knob.x> forms a cycle: it depends on <Node.knob>, which the exporting network drives`
- `Exporting to <Node.knob.x> forms a cycle: it depends on the metadata of <Node>, which depends on the exporting network`

## Deleting

Deleting the network or the export stops driving its targets, which take their own values again. The status bar and the error log say `Deleting <Network> stopped driving N parameters`. Undoing the deletion drives them again.

## Errors

- `"<path>" is not the path of a parameter, such as Node.parameter or Node.parameter.x`
- `Only the parameter in "<path>" may hold * or ?`
- `There is no parameter "<path>"`
- `"<path>" is not a number`
- `The parameter Targets (targets) cannot have an expression`
- `Match is In Order, but Curves selects N curves for M target dimensions`

The warning for By Name dimensions without a curve reads `No curve selected by Curves is named for <Node.knob.x> (<name>)`, listing each such dimension. A selected point curve with no such point on a shape named as a whole by Targets is listed as `No point of the target shapes is named for <name>`.
