# CurveNetWave

Tolerance: none recorded.

Wave makes a curve that follows a repeating shape: a sine, a square, a pulse and more. Use it for anything that should swing, blink or pulse over time.

The optional **in** input takes a set of curves; the wave is added to the curve of the same name, and the others pass through.

## Controls

**Curve Name** is the name of the curve made. The default is wave. It cannot be animated.

**Wave Type** is the shape: Constant, Sine (the default), Gaussian, Triangle, Square or Pulse. It cannot be animated.

**Period** is how long one cycle takes, in seconds. The default is 1. It must be above 0.

**Phase** shifts the wave along its cycle, as a fraction of the cycle from 0 to 1. The default is 0.

**Bias** moves the turning point of the cycle: a value above 0 makes the first half of the cycle longer, and a value below 0 makes it shorter. It must lie between -1 and 1, not including those two. The default is 0.

**Offset** is added to the shape before it is scaled. The default is 0.

**Amplitude** scales the result. The default is 1.

**Decay Rate** makes the wave fade out over time. The default is 0, which means no fade.

**Ramp Slope** adds a steady rise, in units per second. The default is 0.

## How the value is worked out

With t the time in seconds from frame 0 (the frame divided by the frame rate):

value = (shape(p) + Offset) x Amplitude x exp(-Decay Rate x t) + Ramp Slope x t

To find p: x = t / Period + Phase, q is the part of x after the whole number, d = (1 + Bias) / 2, and p = 0.5 x q / d when q is below d, otherwise p = 0.5 + 0.5 x (q - d) / (1 - d). With a Bias of 0, p is just q.

The shapes are:

- Constant: always 1.
- Sine: sin(2 pi p).
- Gaussian: exp(-32 (p - 0.5)^2), a bump in the middle of the cycle.
- Triangle: rises from 0 to 1 over the first quarter, falls to -1 by three quarters, and climbs back to 0.
- Square: +1 while q is below d, otherwise -1.
- Pulse: 1 while q is below d, otherwise 0.

A sample that falls exactly on a jump reads the later side.

Period, Phase, Bias, Offset, Amplitude, Decay Rate and Ramp Slope can be animated or driven by an expression; they are read at every sample.

## Errors

"The period must be above 0 seconds" and "The bias must lie between -1 and 1".

## Curve controls

**Curve Range**, **Start**, **End**, **Override Sample Rate**, **Sample Rate**, **Interpolation**, **Extend Left**, **Extend Right** and **Default Value** are on the Curve page and work as they do on the Constant node.

**Curve Range** chooses the frames covered: Project Range, or Custom with **Start** and **End** in frames. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
