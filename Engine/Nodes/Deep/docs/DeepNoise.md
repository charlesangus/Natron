# DeepNoise

Tolerance: none recorded.

## Behaviour

Makes a matte of 3D noise from the position of every deep sample. Position Data picks the layer holding the positions; its first three channels are read as X, Y and Z, divided by the sample's alpha when Unpremult Position Data is on (a sample with zero alpha is read as stored). The position is taken into the space of the Selection transform and the noise is sampled there, with Noise Evolution as a fourth dimension, and mapped from -1..1 to 0..1. The noise is the same for the same position and controls on every render; its seed is fixed.

Noise Type picks Simplex, Cellular, Cubic, Perlin or Value noise, from the same 4D generators as the Noise node. Frequency scales the position and Noise Evolution for every type. Simplex and Perlin are fractal: Fractal Octaves layers (up to 16) are combined by Fractal Type, each Lacunarity times finer and Fractal Gain times weaker than the last, and the sum is normalised to -1..1. FBM adds the layers, Billow folds each about zero, and Rigid Multi inverts the folded layers into ridges. Cubic, Value and Cellular are a single layer.

Cellular noise searches the feature points of the 3 x 3 x 3 x 3 cells around the position. Distance Function measures them: Euclidean, Manhattan, or Natural (Manhattan plus squared Euclidean distance). Cell Value gives a random value for the nearest point's cell; Distance the nearest distance; the Distance 2 types the distances ranked Cellular Distance Index 0 and 1 (0 the nearest, held to 0..3 and swapped if out of order), alone, summed, subtracted, multiplied or divided. Each distance output is scaled by the largest value it can reach under its Distance Function, so it spans 0..1 after mapping. A position or evolution that is not finite after scaling by Frequency reads as 0.5, as does every position when the Selection transform cannot be inverted.

The Noise Grade controls grade the noise separately for each Output channel, in its layer's order, exactly as DeepGrade grades a value, before Operation combines it with the channel: Replace writes it, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output channels the Source lacks are not created; add them first with DeepAddLayers. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset Position Data layer shows an error and passes the Source through.
