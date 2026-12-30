# CurveNetRename

Tolerance: none recorded.

Rename gives curves new names. Their samples, settings and order stay as they are.

The **in** input takes a set of curves.

## Controls

**Rename From** picks the curves to rename: names separated by spaces, where `*` matches any run of characters and `?` any one character. A name without either may count with `[1-3]` or list letters with `[xyz]`, so `t[xyz]` picks tx, ty and tz. The default `*` picks every curve.

**Rename To** gives the new names: names separated by spaces, where `[1-3]` counts and `[xyz]` lists letters. The names are given in turn to the curves Rename From picks, in the order the curves come in, whatever the order of the names in Rename From. The default is empty, which renames nothing.

Neither control can be animated.

## How the value is worked out

Rename From and Rename To are expanded to two lists. The picked curves, in input order, take the names of the second list one after the other. Every other curve keeps its name.

## Errors

"Rename From matches N curves and Rename To gives M names" when the two counts differ, "The curves "a" and "b" would both be named "c"" when two curves would end up with the same name, and the errors of a malformed name pattern.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the renamed curves. **Use Default Value** gives the renamed curves **Default Value** as their default value instead of the input's. The other curves pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
