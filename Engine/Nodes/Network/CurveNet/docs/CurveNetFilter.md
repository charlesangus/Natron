# CurveNetFilter

Tolerance: none recorded.

Filter smooths curves, finds or sharpens their edges, or removes single-sample spikes.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Type** is the filter: Gaussian (the default) and Box smooth; Left Half Gaussian and Left Half Box smooth with only the current and earlier samples, so the result never anticipates the curve; Edge Detect keeps what a Gaussian removes; Sharpen adds that back on top of the curve; Despike replaces lone samples that stand out from their neighbours. It cannot be animated.

**Effect** blends between the curve (0) and the filtered curve (1, the default).

**Filter Width** is the width of the filter in Units. The default is 0.1. A Gaussian of this width spans six standard deviations. It cannot be animated.

**Spike Tolerance** is, with Despike, how far a sample may lie from the median of its neighbours before it is replaced by that median. The default is 0.1.

**Passes** is how many times the filter runs in a row, each pass filtering the previous result. The default is 1. It cannot be animated.

**Units** is what Filter Width is measured in: Seconds (the default), Frames or Samples. Changing it converts nothing.

Effect and Spike Tolerance can be animated or driven by an expression; they are read at each sample's own frame.

## How the value is worked out

With w the Filter Width in samples, the Gaussian weights are exp(-j^2 / (2 sigma^2)) for j from -R to R, with sigma = w / 6 and R = w / 2 rounded up. The Box weights are equal, for j from -R to R with R = w / 2 rounded down. The left halves keep only the weights for j from -R to 0. The weights are scaled to add up to 1, and sample i becomes the sum of weight(j) x x[i + j]. An R of 0 leaves the curve as it is.

Edge Detect is x minus its Gaussian, and Sharpen is x plus its Edge Detect. Despike compares each sample with the median of the samples from i - R to i + R, with R = w / 2 rounded down but at least 1.

Samples beyond the curve's ends are read through the interpolation and extend modes the Curve page gives the curve (the input's own under From Input), so a cycled curve filters seamlessly. Effect then blends: x + Effect x (filtered - x).

## Errors

"The filter width must be 0 or more" and "The filtered curve ... holds a value too large for a number".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
