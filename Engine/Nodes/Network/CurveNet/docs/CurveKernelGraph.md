# CurveKernelGraph

Tolerance: none recorded.

Curve Kernel Graph builds a curve kernel from a network of kernel nodes. It runs once for every sample of each curve, like a Curve Kernel snippet, in the same kernel language: the network is turned into code and compiled once, and the code is what runs. It lives inside a curve network and nowhere else.

The **in** input takes the curves to change. The curves that match Scope are run, keeping their names, ranges and sample rates; the others pass through. The **in1** input is optional: its curves are read by name.

Inside, the Input 0 and Input 1 nodes stand for in and in1, and the Output node is where the network ends. The Output has one input, **V**: the value connected to it becomes the value of each sample the kernel runs on. With nothing connected to V the samples keep their values, so a new graph passes its curves through. The Input nodes, and any Context node, offer the built-in values a Curve Kernel snippet reads: `I` (the sample's index), `C` (the curve's index), `NumSamples`, `NumCurves`, `Frame` and `Time`, and `V`, the sample's value; Input 1's `V` is in1's curve of the same name at the sample's frame. A Read Attribute node named `V`, of type float, also reads the sample's value, and a Write Attribute node named `V` changes the curve with the value connected to it too. When both the Output's V and a Write Attribute named `V` write, the Output wins: it is the graph's result and is written last, and it shows a warning naming the Write Attribute it overrides. The functions `curveName`, `curveSample` and `curveSampleAt` are reached through Code nodes. Parameter nodes add values the kernel reads by name; a number Parameter is read at every sample's own frame, so an animated one changes along the curve. An unconnected input of a node that is animated is read the same way.

The kernel works in single precision: values are rounded to it on the way in, and a sample whose value the kernel changes is stored back as it comes out. A sample left as it was read keeps its full precision.

## Controls

**Scope** picks the curves to run by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**View Code** shows the code the network generates, with the lines of the selected node and the line that failed to compile highlighted.

## Errors

A network that cannot be turned into code, or whose code does not compile, stops the cook. The message names the inner node at fault, and that node shows the problem too. An empty network passes the curves through.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the curves that are run. **Use Default Value** gives those curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
