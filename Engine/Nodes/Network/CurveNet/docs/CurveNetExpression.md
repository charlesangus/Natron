# CurveNetExpression

Tolerance: none recorded.

Expression sets every sample of each curve to the value of a kernel expression. The curves take up to six expressions in turn, so that, for example, the x, y and z curves of a position can each get their own.

The **in** input takes the curves to set. The curves that match Scope are changed, keeping their names, ranges and sample rates; the others pass through. The **in1** input is optional: its curves are read by name through `@opinput1_V`, `curveSample` and `curveSampleAt`.

## Controls

**Scope** picks the curves to set by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Curves Per Expression** is how many curves in a row take the same expression before the next one is used. The default is 1, and it is at least 1. It cannot be animated.

**Expression Count** is how many expressions are used, from Expression 1. After the last one the curves start again from Expression 1. The default is 1, and it runs from 1 to 6. It cannot be animated.

**Expression 1**, **Expression 2**, **Expression 3**, **Expression 4**, **Expression 5** and **Expression 6** are the expressions. Each defaults to `@V`, which leaves the curve as it is. A blank expression also leaves its curves as they are. The expressions past Expression Count are not used. They cannot be animated.

## How the value is worked out

Counting the curves in Scope from 0 in their order on in, curve c takes expression ((c / Curves Per Expression) mod Expression Count) + 1, with the division rounded down. With the defaults every curve takes Expression 1.

Each expression is compiled once, as the kernel snippet `@V = expression;`, and runs for every sample of its curves exactly as a Curve Kernel with that snippet would. It reads what a Curve Kernel snippet reads: `@V`, `@I`, `@C`, `@NumSamples`, `@NumCurves`, `@Frame`, `@Time`, `@opinput1_V`, `curveName()`, `curveSample(input, curve, index)`, `curveSampleAt(input, curve, frame)` and the node's user parameters through `ch`, `chf`, `chi`, `chv`, `chs` and `chramp`. Numbers are read at every sample's own frame, so an animated parameter changes along the curve. The kernel works in single precision: a sample an expression changes is stored as it comes out, and a sample left as it was read keeps its full precision.

## Errors

An expression that does not compile stops the cook with its number, then "line L, column C:" within the expression and what is wrong, such as "expression 2: line 1, column 4: ...".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the curves that are set. **Use Default Value** gives those curves **Default Value** as their default value instead of the input's, which is also what `@opinput1_V` reads when in1 has no curve of that name. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
