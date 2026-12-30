# CurveNetLag

Tolerance: none recorded.

Lag makes curves follow their input late and smoothly, like something with inertia. It can take a different time rising and falling, swing past its target before settling, and limit how fast it moves.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Method** decides what counts as moving up. Lag Value (the default): the input is above the output. Lag Amplitude: the input is further from 0 than the output. Lag Magnitude moves all the scoped curves together as one vector, with only the up values of the controls below, and its clamps limit the length of the vector's change and of its change of speed, keeping its direction; its curves must share their range and sample rate. It cannot be animated.

**Lag** is the time, in Units, the curves take to cover 90% of a jump, moving up and moving down. The default is 0.1 and 0.1. 0 follows the input exactly.

**Overshoot** is how far the curves swing past their target before settling, moving up and moving down. The default is 0 and 0.

**Clamp Slope** limits how fast the curves change to Max Slope. It is off by default and cannot be animated.

**Max Slope** is the fastest the curves may rise and fall, in value per unit of time. The default is 1 and 1.

**Clamp Acceleration** limits how fast the speed of the curves changes to Max Acceleration. It is off by default and cannot be animated.

**Max Acceleration** is the fastest the speed may grow and shrink, in value per unit of time squared. The default is 1 and 1.

**Units** is the unit of time of Lag, Max Slope and Max Acceleration: Seconds (the default), Frames or Samples. Changing it converts nothing.

Lag, Overshoot, Max Slope and Max Acceleration can be animated or driven by an expression; they are read at each sample's own frame.

## How the value is worked out

With h one sample and L the Lag in the same units, a = exp(-h ln 10 / L), or 0 when L is 0. The output starts on the input, y[0] = x[0], then y[i] = x[i] + (y[i-1] - x[i]) x a. This is exact for an input that holds each sample's value over the step before it, so a jump is covered as 1 - exp(-t ln 10 / L) at every sample.

With Overshoot o, y runs through the same lag again into y2, and the output is y + o x (y - y2).

The clamps then limit the change from one sample to the next: first its change from the previous change (Max Acceleration), then the change itself (Max Slope), using the up value for a rise and the down value for a fall. Under Lag Magnitude both clamps scale the whole step vector alike so its length stays within the up value. The speed before the first sample is 0.

## Errors

"The lag of the curve ... must be 0 or more", "The maximum slope of the curve ... must be 0 or more", "The maximum acceleration of the curve ... must be 0 or more", and, with Lag Magnitude, "Lag Magnitude needs every scoped curve on the same range and rate", naming two curves that differ.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
