# CurveNetKernel

Tolerance: none recorded.

Curve Kernel runs a snippet of kernel code once for every sample of each curve. The snippet reads the sample's value as `@V` and changes the curve by writing it. It is the text form of a Curve Kernel Graph, in the same kernel language.

The **in** input takes the curves to change. The curves that match Scope are run, keeping their names, ranges and sample rates; the others pass through. The **in1** input is optional: its curves are read by name through `@opinput1_V`, `curveSample` and `curveSampleAt`.

## Controls

**Scope** picks the curves to run by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Snippet** is the kernel code. It is empty by default, and an empty snippet passes the curves through. It cannot be animated.

**Create Parameters** adds a user parameter for each name the snippet reads with `ch`, `chf`, `chi`, `chv`, `chs` or `chramp` that the node does not have yet: a float for `ch` and `chf`, an integer for `chi`, a 3D float for `chv`, a string for `chs` and a curve for `chramp`. Pressing it again adds nothing for names that already exist.

## What a snippet reads

| Name | Type | What it is |
| --- | --- | --- |
| `@V` | float | The sample's value; writing it changes the curve. |
| `@I` | int | The sample's index in its curve, from 0. |
| `@C` | int | The curve's index among the curves of in, from 0. |
| `@NumSamples` | int | How many samples the curve has. |
| `@NumCurves` | int | How many curves in has. |
| `@Frame` | float | The frame the sample is at. |
| `@Time` | float | That frame in seconds, at the curve's frame rate. |
| `@opinput1_V` | float | The value at the sample's frame of the curve of the same name on in1, or the curve's default value when in1 has none. It cannot be written. |

`curveName()` is the name of the curve being run. `curveSample(input, curve, index)` reads the curve named `curve` of input 0 or 1 at a sample index, and `curveSampleAt(input, curve, frame)` at a frame, between samples through the curve's interpolation and past its ends through its extend modes. Both read the inputs as they come in, not as the snippet changes them, and give 0 when the input has no such curve. The input must be the number 0 or 1.

`ch`, `chf`, `chi`, `chv`, `chs` and `chramp` read the node's user parameters by name; the name must be a quoted string. Numbers are read at every sample's own frame, so an animated parameter changes along the curve. Strings are read at the first sample's frame. `chramp(name, position)` reads a curve parameter at a position.

The kernel works in single precision: values are rounded to it on the way in, and a sample whose value the snippet changes is stored back as it comes out. A sample left as it was read, such as under `@V = @V;`, keeps its full precision.

## Errors

A snippet that does not compile stops the cook with "line L, column C:" and what is wrong, such as an attribute other than V ("a curve has no attribute"), a write to `@opinput1_V`, an input other than 0 or 1, or a parameter the node lacks.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the curves that are run. **Use Default Value** gives those curves **Default Value** as their default value instead of the input's, which is also what `@opinput1_V` reads when in1 has no curve of that name. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
