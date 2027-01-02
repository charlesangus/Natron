# CurveNetConstant

Tolerance: none recorded.

Constant makes curves that hold a value you type, one row for each curve name pattern. Use it for values that you want to set by hand, animate with keyframes, or drive with an expression.

The optional **in** input takes a set of curves; the curves made here are added to the ones of the same name, and the others pass through.

## Rows

**Row Count** is how many rows the node has, from 0 to 1024. The default is 1. Each row sits in a group called Row 1, Row 2 and so on.

**Name** is the curve name of the row. The default is curve1, curve2 and so on. A name can be a pattern that makes several curves at once. Write several names separated by spaces; `[1-3]` counts from 1 to 3; `[xyz]` lists letters. So `t[xyz]` makes the curves tx, ty and tz. Name cannot be animated.

**Value** is the number the curve holds. The default is 0. It can be animated, linked or driven by an expression, and is read at every sample frame. All curves made by one row hold the same value.

Two rows cannot make the same curve name. The error names the curve and both rows.

## Curve controls

The controls on the Curve page are shared by Constant, Wave, Noise and Fetch Knob.

**Curve Range** chooses the frames the curves cover. Project Range uses the project's frame range. Custom uses **Start** and **End**, in frames; they are enabled only when the range is Custom. The range cannot end before it starts. When End falls between two samples, the later sample is the last one.

**Override Sample Rate** turns on **Sample Rate**, in samples per second. With it off, the rate is the project frame rate: one sample per frame. The sample rate and the frame rate must be above 0.

**Interpolation** is how values between samples are worked out: Hold keeps the earlier sample, Linear (the default) draws straight lines, and Cubic draws a smooth curve.

**Extend Left** and **Extend Right** decide what the curve does before its first sample and after its last one. Hold (the default) keeps the end value. Default Value uses **Default Value**, which is 0 unless you change it. Cycle repeats the curve. Mirror repeats it back and forth. Slope carries on in a straight line along the slope at the end.

**Default Value** is the number used outside the range when Extend is set to Default Value.

A disabled node, or a disabled group around it, passes its first input through unchanged.

Frames are converted to seconds with the project frame rate. Controls that decide the shape of the whole curve, such as the name, cannot be animated. A control that can be animated, linked or driven by an expression is read at every sample; any other is read once. An expression on a control that is read once is evaluated at frame 1.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
