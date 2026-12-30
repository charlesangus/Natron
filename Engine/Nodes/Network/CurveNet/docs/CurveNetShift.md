# CurveNetShift

Tolerance: none recorded.

Shift moves curves in time. Their samples, sample rate and everything else stay as they are; only the frame of their first sample changes.

The **in** input takes a set of curves. The curves that match Scope are moved; the others pass through. The optional **in1** input, revealed through Show Port, takes curves whose interval relative Start and End are measured from, which lines several sets of curves up with one another.

## Controls

**Scope** picks the curves to move by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Reference** is which end of each curve is placed: Start Position (the default) puts its first sample at Start, End Position puts its last sample at End.

**Unit Values** is how Start and End are measured: Absolute takes them as times from frame 0, and Relative To Start End (the default) measures Start from each curve's first sample and End from its last, so that 0 leaves the curves where they are. With curves in the in1 input, relative times are measured from their interval instead: Start from their earliest first sample, End from their latest last sample.

**Start** is where the first sample goes, in Units, when Reference is Start Position. The default is 0.

**End** is where the last sample goes, in Units, when Reference is End Position. The default is 0.

**Scroll Offset** moves the curves further, in Units, after Start or End has placed them. The default is 0.

**Units** is the unit of Start, End and Scroll Offset: Seconds (the default), Frames or Samples, a sample being one step of each curve at its own sample rate. Changing it converts nothing.

None of the controls can be animated.

## How the value is worked out

Each time in Units is turned into frames with the curve's own sample rate and frame rate. With Start Position, the new first frame is Start, plus the old first frame (or in1's earliest) when relative. With End Position, the new last frame is End, plus the old last frame (or in1's latest) when relative, and the first frame follows from the curve's unchanged length. Scroll Offset is then added.

## Errors

"Start, End and Scroll Offset must be numbers" and "The new start of the curve ... is too large for a number".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
