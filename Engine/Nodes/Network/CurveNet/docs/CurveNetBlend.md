# CurveNetBlend

Tolerance: none recorded.

Blend blends the curves of several inputs by weight curves, proportionally or as differences from a base, with rotations blended along the shortest path.

It has eight inputs, **in** and **in1** to **in7**. The node starts with in, in1 and in2; the others are revealed through Show Port, and an input takes its place by its port name, whatever the order the ports were shown in. The in input holds the weight curves; in1 to in7 are the sources, and in1 is the base. The base's curves in Scope are the output curves, each blended with the curve of the same name in every other source that has one; sources without it take no part in that curve. The base's curves outside Scope pass through unchanged and in their place.

The first weight curve, in the in input's order, weighs in1, the next in2, and so on; a source with no weight curve weighs 0. Each output curve is on the frame range and sample rate of the first weight curve, or on the base curve's own when in has no curves, and the weights and sources are read at its samples.

## Controls

**Scope** picks the base's curves to blend, by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Method** is how the sources are blended. Proportional (the default) weighs each source by its weight over the sum of the weights, so that weights that do not add up to 1 are scaled until they do; where the weights sum to 0 the output is the base. Difference adds to the base each later source's difference from it, times that source's weight: all weights at 0 give the base, one weight at 1 and the others at 0 give that source, and weights above 1 or below 0 exaggerate or reverse a source.

**Omit First Weight Curve** is for Method Difference, where the base's weight has no effect: when on, the first weight curve weighs in2 instead of in1. Off by default, and unused with Proportional.

**Rotation Blending** is how a rotation, three curves in Scope named `<prefix>rx`, `<prefix>ry` and `<prefix>rz` holding angles in degrees, is blended. Euler (the default) blends each angle like any other curve. Shortest Path Linear blends the rotations along the shortest arc between them, so a blend never flips or swings the long way round. Shortest Path Fast Linear approximates that with a quicker normalised linear blend, which keeps the shortest path but moves at an uneven speed. A rotation is blended only with sources that have all three of its curves.

**Use Rotation Hint** is for the Shortest Path choices: when on, the first blended rotation is turned back into the angles nearest Rotation Hint. Off (the default) gives the angles between -180 and 180, with Y between -90 and 90. Every later sample takes the angles nearest the sample before it, so the output curves do not jump by a turn.

**Rotation Hint** is the X, Y and Z angles in degrees the first blended rotation is kept near when Use Rotation Hint is on. The default is 0 0 0.

None of the controls can be animated.

## How a rotation is blended

The three angles are a rotation applied about X first, then Y, then Z. Each source's angles are turned into that rotation, the rotations are blended as Method says, and the result is turned back into angles. Of the angle triples that give the same rotation, which differ by whole turns or by turning X and Z by half a turn while mirroring Y, the output takes the one nearest the previous sample's angles, or the hint for the first sample.

## Errors

None of its own; the errors of the inputs.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each base curve's own; any other choice replaces it on the blended curves. **Use Default Value** gives the blended curves **Default Value** as their default value instead of the base curve's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
