# CurveNetLimit

Tolerance: none recorded.

Limit keeps curves within a range and steps them into even increments. It can clamp a curve between two values, wrap it around like an angle, bounce it back and forth, make it positive, stretch it to fill -1 to 1, round its values to a grid, or hold it still between regular moments so that it moves in jumps.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Type** is how values beyond Minimum and Maximum are brought back: Off (the default) leaves them, Clamp cuts them to the nearer limit, Loop wraps them round to the other end, and Zigzag reflects them back and forth between the limits. It cannot be animated.

**Maximum** is the highest value kept. The default is 1.

**Minimum** is the lowest value kept. The default is -1. If Minimum is above Maximum the two are swapped. With Loop, Maximum itself reads as Minimum. When both are equal, every value becomes that value.

**Positive Only** drops the sign of every value. It is off by default and cannot be animated.

**Normalize** scales and shifts each curve so that its lowest sample becomes -1 and its highest +1. A flat curve becomes 0. It is off by default and cannot be animated.

**Quantize Value** steps the values to Value Offset plus a whole number of Value Steps: Off (the default), Ceiling rounds up, Floor rounds down, and Round goes to the nearest. It cannot be animated.

**Value Step** is the distance between two quantized values. The default is 1, and it must be above 0.

**Value Offset** is the value the steps are counted from. The default is 0.

**Quantize Index** holds each curve still between moments Index Step apart, so that it moves in jumps. Ceiling takes the value at the next of these moments, Floor at the previous one, and Round at the nearest. The default is Off. It cannot be animated.

**Index Step** is the time between two of those moments, in Units. The default is 1, and it must be above 0. It cannot be animated.

**Index Offset** is where the moments start, in Units after the curve's first sample. The default is 0. It cannot be animated.

**Units** is what Index Step and Index Offset are measured in: Seconds (the default), Frames or Samples. Changing it converts nothing.

Maximum, Minimum, Value Step and Value Offset can be animated or driven by an expression; they are read at each sample's own frame.

## How the value is worked out

The steps run in this order: Quantize Index, then Quantize Value, then Normalize, then Positive Only, then Type.

With s the Index Step and o the Index Offset in samples, sample i takes the input at o + s x q((i - o) / s), where q is the ceiling, floor or rounding; a position between two samples reads the curve through the interpolation the Curve page gives it, and one past the ends through the extend modes it gives it (the input's own under From Input). With step v and offset w, a value x becomes w + v x q((x - w) / v).

Loop maps x to Minimum + the remainder of (x - Minimum) over (Maximum - Minimum). Zigzag does the same over twice that width and folds the second half back down.

## Errors

"The value step must be above 0" and "The index step must be above 0", when the matching quantize is on.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
