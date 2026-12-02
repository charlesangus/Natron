# DeepIDMatte

Tolerance: none recorded.

## Behaviour

Makes a matte from an ID channel of every deep sample. ID Channel picks the channel, divided by the sample's alpha when Unpremult ID is on (a sample with zero alpha is read as stored). The matte is 1 where the ID is within Tolerance of ID, strictly, and 0 elsewhere.

Picking a colour into ID Pick, in a viewer showing the ID channel in red, sets ID to the picked red value. The other channels of the pick are ignored.

Operation combines the matte with each Output channel: Replace writes the matte, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output channels the Source lacks are not created; add them first with DeepAddLayers. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset ID Channel shows an error and passes the Source through.
