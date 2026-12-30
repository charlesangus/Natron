# CurveNetStretch

Tolerance: none recorded.

Stretch fits the whole of each curve into a new interval, keeping its shape and its sample rate: the curve is stretched or compressed to the new start and end, and its samples are made anew.

The **in** input takes a set of curves. The curves that match Scope are stretched; the others pass through.

## Controls

**Scope** picks the curves to stretch by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Resample Method** is how the new samples are made from the old ones:

- No Interpolation takes the nearest old sample.
- Linear (the default) draws a straight line between the two old samples around each new one. Where the curve is compressed, so that the old samples are more than one new step apart, each new sample is the mean of that line over the stretch of old samples it stands for.
- Cubic draws a smooth cubic through the four old samples around each new one. It is smoother than Linear but can overshoot sharp changes.
- Pulse Preserve is Linear, except that a pulse, a value other than 0 whose neighbours are 0, keeps its height and stays one sample wide. Where two pulses land on the same new sample, the larger one wins.
- Constant Area keeps the area under the curve: each new sample adds up the old samples it covers, so stretching to twice the length halves the values.

**Unit Values** is how Start and End are measured: Absolute takes them as times from frame 0, and Relative To Start End (the default) measures Start from each curve's first sample and End from its last, so that 0 and 0 keep the whole curve.

**Start** is the start of the new interval, in Units. The default is 0.

**End** is the end of the new interval, in Units. The default is 0.

**Length Scale** scales the length of the new interval, keeping its start: 2 doubles it and 0.5 halves it. It is at least 0, and the default is 1.

**Reverse Interval** reverses the curves so that they play backwards. It is off by default.

**Units** is the unit of Start and End: Seconds (the default), Frames or Samples, a sample being one step of each curve at its own sample rate. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Start and End are turned into frames with each curve's own sample rate and frame rate, then rounded to the nearest sample of the curve, i and j. The new curve starts at sample i and has round((j - i) * Length Scale) + 1 samples at the curve's own rate. The whole of the input curve is spread over them: except with Constant Area, the first new sample sits on the first old one and the last on the last. With Constant Area each old sample covers one step, from half a step before it to half a step after, the new samples cover the same extent in equal steps, and each is the sum of the old ones it covers, weighted by how much of each it covers. A curve whose sample count does not change keeps its samples exactly. Reverse Interval then reverses the new samples. A curve without samples stays empty.

## Errors

"Start and End must be numbers", "Length Scale must be a number of at least 0", "End is before Start on the curve ..." and "The interval of the curve ... is too long".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. Interpolation there is how the curves are read between their samples afterwards, not how Stretch makes them: that is Resample Method. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
