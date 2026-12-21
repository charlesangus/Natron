# ChannelNoise

Tolerance: none recorded.

Noise makes channels of random-looking values that change smoothly or jaggedly over time. Use it for wobble, shake, drift and flicker.

The optional **in** input takes a set of channels; the noise is added to the channel of the same name, and the others pass through.

Each channel's noise depends only on the **Seed** and on the channel's name, so adding another channel never changes the others. The result does not depend on how many threads are used.

## Controls

**Channel Name** names the channel. The default is noise. Like a Constant node's names, it can be a pattern that makes several channels, such as `n[xyz]`, and each one gets its own noise. It cannot be animated.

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

**Constraint** pins the channel down after all of that:

- None: nothing is pinned.
- Start: the first sample equals **Start Value**.
- Start And End: the first sample equals **Start Value** and the last equals **End Value**.
- Mean: the average of the channel equals **Mean Value**.

**Start Value**, **End Value** and **Mean Value** default to 0. Each is enabled only when the Constraint uses it.

## Order of work

The base noise comes first, then Exponent, Integrals, Normalize, Amplitude and finally Constraint.

## Range

Sparse, Hermite, Harmonic Summation and Random do not depend on the channel range when Integrals is 0, Normalize is off and Constraint is None. Brownian, Integrals, Normalize and any other Constraint use the whole channel, so changing the range changes the values.

Period, Harmonic Spread, Roughness, Exponent and Amplitude can be animated or driven by an expression and are read at every sample. The others are read once.

## Channel controls

**Channel Range** chooses the frames covered: Project Range, or Custom with **Start** and **End** in frames. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.
