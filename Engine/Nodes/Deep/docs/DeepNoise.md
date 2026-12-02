# DeepNoise

Tolerance: none recorded.

## Behaviour

Makes a matte of 3D noise from the position of every deep sample. Position Data picks the layer holding the positions; its first three channels are read as X, Y and Z, divided by the sample's alpha when Unpremult Position Data is on (a sample with zero alpha is read as stored). The position is taken into the space of the Selection transform and the noise is sampled there, with Noise Evolution as a fourth dimension, and mapped from -1..1 to 0..1. The noise is the same for the same position and controls on every render; its seed is fixed.

Noise Type picks Simplex, Cellular, Cubic, Perlin or Value noise. Frequency scales every type. Simplex and Perlin are fractal: Fractal Octaves layers are combined by Fractal Type, each Lacunarity times finer and Fractal Gain times weaker than the last. Cellular noise is shaped by Distance Function, Cellular Type and the two Cellular Distance Indices (held to 0..3). A position too far out for the noise lattice reads as 0.5, as does every position when the Selection transform cannot be inverted.

The Noise Grade controls grade the noise separately for each Output channel, in its layer's order, exactly as DeepGrade grades a value, before Operation combines it with the channel: Replace writes it, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output channels the Source lacks are not created; add them first with DeepAddLayers. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset Position Data layer shows an error and passes the Source through.
