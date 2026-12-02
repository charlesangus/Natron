# DeepNormalMatte

Tolerance: none recorded.

## Behaviour

Makes a matte from the normal of every deep sample. Normal Data picks the layer holding the normals; its first three channels are read as X, Y and Z, divided by the sample's alpha when Unpremult Normal Data is on (a sample with zero alpha is read as stored). The matte is 1 where the angle between the normal and Direction is at most Angle degrees, falls linearly to 0 over the next Falloff degrees, and the ramp is raised to one over Falloff Gamma. A Falloff of 0 gives a hard edge. Neither the normal nor Direction need be unit length; a zero normal or a zero Direction gives a matte of 0.

The defaults select normals facing up: Direction (0, 1, 0), Angle 30, Falloff 15, Falloff Gamma 1.

Operation combines the matte with each Output channel: Replace writes the matte, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output channels the Source lacks are not created; add them first with DeepAddLayers. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset Normal Data layer shows an error and passes the Source through.
