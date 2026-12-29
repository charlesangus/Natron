# CurveNetDelete

Tolerance: none recorded.

Delete removes curves from a set, or keeps only them. The kept curves pass through unchanged and in their order.

The **in** input takes a set of curves.

## Controls

**Delete** is what happens to the selected curves: Scoped Curves (the default) removes them and keeps the others, Non Scoped Curves keeps them and removes the others.

**Select Curves** is how curves are selected: By Names (the default) uses Curve Names, By Numbers uses Curve Numbers.

**Curve Names** lists the names of the curves to select, separated by spaces, where `*` matches any run of characters and `?` any one character. The default is empty, which selects none.

**Curve Numbers** lists the numbers of the curves to select, counting from 0 in input order: numbers and ranges separated by spaces or commas. `2` is one curve, `2-5` the curves 2 to 5, `1-9:2` every second curve from 1 to 9, and `5-2` counts down. The default is empty, which selects none.

**Curve Value** narrows the selection by the values of the samples: Off (the default) does not look at them, Completely Within Range keeps in the selection the curves whose samples all lie in Value Range, Partially Within Range those with at least one sample in it, and Completely Outside Range those with none in it.

**Value Range** is the lowest and the highest value Curve Value tests against, both included. The default is 0 to 1.

**Select Constant Valued Curves** narrows the selection to the curves whose samples all hold the same value. It is off by default.

None of the controls can be animated.

## How the value is worked out

A curve is selected when its name or number is listed, when its samples pass Curve Value, and, with Select Constant Valued Curves on, when they are all equal. Each test looks only at the curve's samples, not at the values its extend gives outside them.

## Errors

"Curve Numbers holds "x", which is not a number, a range A-B or a range A-B:S with a step above 0".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the kept curves. **Use Default Value** gives the kept curves **Default Value** as their default value instead of the input's.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
