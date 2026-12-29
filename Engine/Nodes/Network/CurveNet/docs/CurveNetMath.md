# CurveNetMath

Tolerance: none recorded.

Math combines curves within each input and across inputs, and offsets, scales and remaps their values.

It has eight inputs, **in** and **in1** to **in7**. The node starts with in and in1; the others are revealed through Show Port, and an input takes its place by its port name, whatever the order the ports were shown in. The in input's curves outside Scope pass through unchanged and in their place.

## Controls

**Scope** picks the curves to work on, in every input, by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Pre Op** is an operation on every input value before anything else: Off (the default) leaves it, Negate flips its sign, Positive takes its absolute value, Root its square root, Square multiplies it by itself and Inverse takes 1 over it.

**Combine Curves** combines the curves in Scope of each input into one curve, named after the input's first. Off (the default) keeps them apart. Add sums the values, Subtract takes the later ones from the first, Multiply multiplies them, Divide divides the first by the later ones in turn, Average averages them, Minimum and Maximum take the lowest and the highest, and Length takes the square root of the sum of their squares.

**Combine Inputs** combines the paired curves of the inputs into one curve each, named after the in input's curve, with the same choices as Combine Curves. Off (the default) uses the in input alone.

**Post Op** is an operation on every value after Combine Inputs, with the same choices as Pre Op. The default is Off.

**Match By** is how Combine Inputs pairs curves: Curve Name (the default) pairs each curve of the in input with the curve of the same name in each other input. Curve Number pairs them by their place among each input's curves in Scope; there are as many output curves as the input with the most has, an input with fewer repeats its curves from its first, and each output curve is named after the first input that has a curve in that place, with a number appended when the name is taken. It is not used when Combine Curves is on, as each input then gives one curve.

**Match Failure** is what happens when an input has no curve to pair: when it lacks a name with Curve Name, has fewer curves than the others with Curve Number, or has no curve in Scope with Combine Curves on. Error (the default) stops the cook, Warning warns and combines the curves that were found, and Ignore combines them silently.

**Align** is the frame range each combined curve is read over. Extend To Min Max (the default) runs from the earliest start to the latest end and reads each curve where it is, through its extend modes outside its samples. Stretch To Min Max stretches each curve over that range. Shift To Minimum and Shift To Maximum move every curve to start at the earliest start, or end at the latest end, over the length of the longest curve. Shift To First Interval, Trim To First Interval and Stretch To First Interval use the first curve's range, moving each curve to start there, reading it where it is or stretching it onto it. Trim To Smallest Interval and Stretch To Smallest Interval use the latest start to the earliest end; curves that do not overlap are an error.

**Rate Match** is the sample rate the curves combined into one are read at when their rates differ: First Input (the default) takes the first curve's, Maximum the highest, Minimum the lowest, and Error refuses different rates.

**Pre Add** is added to every value before Multiply. The default is 0.

**Multiply** multiplies every value, after Pre Add and before Post Add. The default is 1.

**Post Add** is added to every value after Multiply. The default is 0.

**From Range** is the range of values mapped onto To Range: its first end goes to To Range's first end and its second to the second, and the values between and beyond follow in proportion. The default is 0 to 1. Its two ends must differ unless the two ranges are equal.

**To Range** is the range From Range is mapped onto. The default is 0 to 1; equal ranges leave the values as they are.

Pre Add, Multiply, Post Add, From Range and To Range may be animated, and are read at every sample. The other controls cannot be animated.

## How the value is worked out

The curves that make one output curve are aligned together, and the output curve takes the frame and settings of the first of them. At each sample, Pre Op is applied to each curve's value, Combine Curves combines the values of each input, Combine Inputs combines those of the inputs, then Post Op, Pre Add, Multiply and Post Add follow, and finally From Range is mapped onto To Range. A step that does nothing, such as adding 0 or mapping a range onto itself, is skipped, so that Multiply 2 alone doubles every value exactly.

A value that is not a finite number, from a division by zero, the root of a negative number or the inverse of 0, becomes the curve's default value, with a warning naming the curve.

## Errors

"The in1 input has no curve tx" and the other failures of Match Failure when it is Error, "From Range runs from 1 to the same value", and the errors of Align and Rate Match: curves of different rates under Error, and curves that do not overlap under the Smallest Interval choices.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each source curve's own; any other choice replaces it on the computed curves. **Use Default Value** gives the computed curves **Default Value** as their default value instead of the input's, which is also the value a non-finite result takes. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
