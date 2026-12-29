# CurveNetSpring

Tolerance: none recorded.

Spring makes curves move like a mass on a damped spring: pulled towards their input, or pushed by it, so that they bounce and settle. Use it for secondary motion, such as an antenna following a moving car.

The **in** input takes a set of curves. The curves that match Scope are changed, keeping their range and sample rate; the others pass through.

## Controls

**Scope** picks the curves to change by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Spring Constant** is the stiffness of the spring: the higher, the faster the curves swing back. The default is 100.

**Mass** is the mass on the spring: the heavier, the slower and wider it swings. The default is 1, and it must be above 0.

**Damping Constant** is how quickly the swinging dies down. The default is 1. 0 swings forever.

**Input Effect** is what the input is: Position (the default), where the spring pulls the mass towards, or Force, pushing the mass. It cannot be animated.

**Initial Conditions From Curve** starts the mass where the input starts, moving at the input's first slope. With Input Effect Force it starts at rest where the first force holds it. It is on by default and cannot be animated.

**Initial Position** is where the mass starts, with Initial Conditions From Curve off. The default is 0. It cannot be animated.

**Initial Speed** is how fast the mass starts, in value per second, with Initial Conditions From Curve off. The default is 0. It cannot be animated.

Spring Constant, Mass and Damping Constant can be animated or driven by an expression; they are read at each sample's own frame.

## How the value is worked out

With k the Spring Constant, m the Mass, c the Damping Constant and u the input, the position x follows m x'' = k (u - x) - c x' for Position, and m x'' = u - k x - c x' for Force, with time in seconds. Each sample step holds u at the step's last sample and advances the position and speed by the exact solution over the step, so the result does not depend on the sample rate beyond that.

## Errors

"The mass of the curve ... must be above 0", "The initial position and speed must be numbers" and "The spring on the curve ... moves too far for a number".

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each input curve's own; any other choice replaces it on the changed curves. **Use Default Value** gives the changed curves **Default Value** as their default value instead of the input's. Curves outside Scope pass through as they are.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
