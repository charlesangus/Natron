# CurveNetNoise

Tolerance: none recorded.

Noise makes curves of random-looking values that change smoothly or jaggedly over time. Use it for wobble, shake, drift and flicker.

The optional **in** input takes a set of curves; the noise is added to the curve of the same name, and the others pass through.

Each curve's noise depends only on the **Seed** and on the curve's name, so adding another curve never changes the others. The result does not depend on how many threads are used.

## Controls

**Curve Name** names the curve. The default is noise. Like a Constant node's names, it can be a pattern that makes several curves, such as `n[xyz]`, and each one gets its own noise. It cannot be animated.

**Noise Type** is the kind of noise. It cannot be animated.

- Sparse (the default): smooth gradient noise.
- Hermite: a smooth curve through a random value and slope at every whole period.
- Harmonic Summation: layers of Sparse noise added together.
- Brownian: a random walk. It starts at 0 at the first sample, and its spread grows with the time from the start, in steps of one **Period**.
- Random: white noise, a new random value at every sample, whatever the period.

**Seed** picks one of many different noises. It is a whole number from -1000000 up. The default is 1.

**Period** is the time in seconds of one noise feature. The default is 1. Longer periods make slower noise. It must be above 0. Random ignores it, unless **Integrals** is above 0. Its control is disabled in that case.

**Harmonics** is the number of layers. The default is 3; the least is 1. **Harmonic Spread** is how much faster each layer is than the one before (the default is 2), and **Roughness** is how much of the strength each layer keeps (the default is 0.5). These three controls apply to Harmonic Summation only and are disabled for the other types.

**Exponent** shapes the values: each value keeps its sign and its size is raised to this power. The default is 1, which changes nothing. It must be above 0.

**Integrals** is how many times the noise is summed over time. The default is 0. Each one makes the result smoother and slower.

**Normalize**, when on, scales the result so that it spans exactly -1 to 1. A flat result becomes 0.

**Amplitude** scales the result. The default is 1.

**Constraint** pins the curve down after all of that:

- None: nothing is pinned.
- Start: the first sample equals **Start Value**.
- Start And End: the first sample equals **Start Value** and the last equals **End Value**.
- Mean: the average of the curve equals **Mean Value**.

**Start Value**, **End Value** and **Mean Value** default to 0. Each is enabled only when the Constraint uses it.

## Order of work

The base noise comes first, then Exponent, Integrals, Normalize, Amplitude and finally Constraint.

## Range

Sparse, Hermite, Harmonic Summation and Random do not depend on the curve range when Integrals is 0, Normalize is off and Constraint is None. Brownian, Integrals, Normalize and any other Constraint use the whole curve, so changing the range changes the values.

Period, Harmonic Spread, Roughness, Exponent and Amplitude can be animated or driven by an expression and are read at every sample. The others are read once.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, or Custom with **Start** and **End** in frames. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it, so a curve named translate_x drives translate.x. **Export Prefix** is a node path found as the node part of a Fetch Knob path is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
