# DeepNormalMatte

Tolerance: none recorded.

## Behaviour

Makes a matte from the normal of every deep sample. Normal Data picks the layer holding the normals; its first three channels are read as X, Y and Z, divided by the sample's alpha when Unpremult Normal Data is on (a sample with zero alpha is read as stored). The matte is 1 where the angle between the normal and Direction is at most Angle degrees, falls linearly to 0 over the next Falloff degrees, and the ramp is raised to one over Falloff Gamma. A Falloff of 0 gives a hard edge. Neither the normal nor Direction need be unit length; a zero normal or a zero Direction gives a matte of 0.

The defaults select normals facing up: Direction (0, 1, 0), Angle 30, Falloff 15, Falloff Gamma 1.

Operation combines the matte with each Output channel: Replace writes the matte, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output defaults to deepMatte.alpha, a one-channel project layer, so the matte is kept apart from the colour. An Output layer the Source lacks is added to the output, starting at 0, and the matte is written into it; choosing New layer... in Output creates a project layer to write to. Set Output to rgb to write the matte into the colour instead. To see the matte, flatten with DeepToImage and view the deepMatte layer, or copy deepMatte.alpha into the colour with DeepShuffle. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset Normal Data layer shows an error and passes the Source through.
