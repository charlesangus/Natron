# DeepPositionMatte

Tolerance: none recorded.

## Behaviour

Makes a matte from the position of every deep sample. Position Data picks the layer holding the positions; its first three channels are read as X, Y and Z, divided by the sample's alpha when Unpremult Position Data is on (a sample with zero alpha is read as stored). The position is taken into the space of the Selection transform, where the shape is the sphere of radius 1 or the cube from -1 to 1. The matte is 1 inside, falls to 0 at the surface over Falloff (0 gives a hard edge), is raised to one over Falloff Gamma, and is shaped by Falloff Type: Smooth uses a smoothstep, Linear a straight ramp. A selection whose transform cannot be inverted gives a matte of 0 everywhere.

Picking a colour into Center, in a viewer showing the position layer, moves the selection there: the picked R, G and B set the Selection's Translate, in one undo step. Alpha is ignored.

Deep Pick reads the point from the deep samples instead of the flattened image the viewer shows. Turn on its picker button, then Ctrl + click a viewer: the Source's samples at the clicked pixel are read, and the one Sample Area names, Closest (smallest Z, the default) or Furthest (largest Z), gives its Position Data, divided by its alpha when Unpremult Position Data is on. That position sets Center and the Selection's Translate in one undo step. A pixel with no samples, or a Source that is not deep there, changes nothing.

Operation combines the matte with each Output channel: Replace writes the matte, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output channels the Source lacks are not created; add them first with DeepAddLayers. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset Position Data layer shows an error and passes the Source through.
