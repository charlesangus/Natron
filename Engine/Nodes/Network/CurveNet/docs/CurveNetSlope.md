# CurveNetSlope

Tolerance: none recorded.

Slope turns curves into their rate of change: a position into a speed, a speed into an acceleration. Area does the opposite.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Type** is what is computed: Slope (the default) differentiates once, Acceleration twice, and Acceleration Of Slope three times. It cannot be animated.

**Method** is which samples each difference is taken between: Previous And Current, Current And Next, or Previous And Next (the default), which is centred. Previous And Current never looks ahead in time. It cannot be animated.

**Units** is the unit of time of the result: Seconds (the default) gives value per second, Frames value per frame, and Samples value per sample. Changing it converts nothing.

## How the value is worked out

With x the samples and s the samples per unit of time, one pass gives:

- Previous And Current: (x[i] - x[i-1]) x s; the first sample takes the second's value.
- Current And Next: (x[i+1] - x[i]) x s; the last sample takes the one before's value.
- Previous And Next: (x[i+1] - x[i-1]) x s / 2. The ends use (-3 x[0] + 4 x[1] - x[2]) x s / 2 and (3 x[n-1] - 4 x[n-2] + x[n-3]) x s / 2, so that a parabola has its exact slope everywhere. With only two samples both take (x[1] - x[0]) x s.

Acceleration and Acceleration Of Slope repeat the pass on the result. A curve with a single sample has a slope of 0.

## Errors

"The slope of the curve ... is too large for a number".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
