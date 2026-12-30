# CurveNetSwitch

Tolerance: none recorded.

Switch passes one of its inputs through unchanged.

It has eight inputs, **in** and **in1** to **in7**. The node starts with in and in1; the others are revealed through Show Port.

## Controls

**First Input Is Index** takes the index from the in input instead of Index: the value of its first curve at frame 1, rounded down. Index 0 then picks in1 and index k picks in*k+1*. It is off by default, and cannot be animated.

**Index** is which input passes through: 0 picks in and k picks in*k*. The default is 0. It is read at frame 1, and is not used while First Input Is Index is on.

## How the value is worked out

An index below 0 is taken as 0, and an index past the last connected input as that input, with a warning either way. Picking an input that is not connected gives no curves. The picked input's curves are copied exactly.

## Errors

None of its own. With First Input Is Index on and no curve in the in input, index 0 is used with a warning.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the passed curves. **Use Default Value** gives the passed curves **Default Value** as their default value instead of the input's.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
