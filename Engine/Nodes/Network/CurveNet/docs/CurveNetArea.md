# CurveNetArea

Tolerance: none recorded.

Area turns curves into the running area under them: a speed into a position, an acceleration into a speed. It undoes Slope, up to the constants.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Order** is how many times the curves are integrated: First (the default), Second or Third.

**First Constant** is added to every sample after the first integration, such as a starting position. The default is 0.

**Second Constant** is added after the second integration, when Order is Second or Third. The default is 0.

**Third Constant** is added after the third integration, when Order is Third. The default is 0.

**Unit Values** is how Start and End are measured: Absolute takes them as times from frame 0, and Relative To Start End (the default) counts Start forward from each curve's first sample and End from its last, so that 0 and 0 cover the whole curve.

**Start** is where the area begins, in Units. The default is 0.

**End** is where the area stops, in Units. The default is 0.

**Units** is the unit of time: Seconds (the default), Frames or Samples. It sets the units of Start and End, and the area is in value times that unit. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Start and End are rounded to the nearest sample and kept inside the curve; call them s and e. With h the length of one sample in Units, a pass uses the trapezoidal rule: y[s] = 0 and y[i] = y[i-1] + (x[i-1] + x[i]) x h / 2 up to e. Before s the result is 0, after e it holds y[e]. The pass's constant is then added to every sample, and the next pass integrates that result. When End falls before Start, the result is only the constants.

## Errors

"Start, End and the constants must be numbers" and "The area of the curve ... is too large for a number".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
