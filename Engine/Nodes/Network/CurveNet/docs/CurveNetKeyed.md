# CurveNetKeyed

Tolerance: none recorded.

Keyed Curves makes curves from keyframes it holds. Each curve is an animated parameter of its own on the Keyed Curves page, named after the curve, so its keyframes show and can be edited in the Curve Editor and the Dope Sheet. The curve's value at a sample is that parameter's value at the frame of the sample: between keyframes it follows their interpolation, and before the first and after the last it holds the end value.

The curves are made by the tools that write them, such as following the motion of a shape, and from Python. They are saved, loaded, copied and undone with the node. A curve with no keyframes holds 0.

## Follow layers

A follow of motion vectors in Roto, RotoPaint or SplineWarp writes into a Keyed Curves node named after the shape, such as `Bezier1Layer`, in the host's follow layer network (`Roto1FollowLayer`). Its curves are named as the Shape node names them, after the shape's name when the curve was made: `Bezier1_p0_x` and `Bezier1_f0_y` for a point and a feather point, `translate_x` and `translate_y`, and `extraMatrix_0` to `extraMatrix_8`. A point, feather point or translate curve holds the offset the follow added on top of the shape's own keys; the extra matrix curves hold the whole matrix. Only the part after the shape's name says what a curve drives, so renaming the shape keeps its layer. After its last keyframe a curve holds its last value, so a shape keeps its last followed offset past the frames the follow reached. A follow over existing curves replaces their keyframes within the followed frames only. Editing these keyframes in the Curve Editor or the Dope Sheet changes the shape as the follow did.

The optional **in** input takes a set of curves; the curves made here are added to the ones of the same name, and the others pass through.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic: how values between samples are worked out, not the interpolation of the keyframes. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

A disabled node, or a disabled group around it, passes its first input through unchanged.

## Export

**Export**, **Export Mode** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Mode** at Replace (the default) gives the parameters the curves' values in place of their own; at Add the curves are added to their own values. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. A curve whose name matches no parameter of that node is listed in a warning on this node. None of the three makes the node cook again. To drive the points of a shape, connect the node to an Export node. For conflicts, cycles and deleting, see the Export node.
