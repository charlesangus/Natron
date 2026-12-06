# DeepIDMatte

Tolerance: none recorded.

## Behaviour

Makes a matte from an ID channel of every deep sample. ID Channel picks the channel, divided by the sample's alpha when Unpremult ID is on (a sample with zero alpha is read as stored). The matte is 1 where the ID is within Tolerance of ID, strictly, and 0 elsewhere.

Picking a colour into ID Pick, in a viewer showing the ID channel in red, sets ID to the picked red value. The other channels of the pick are ignored.

Deep Pick reads the ID from the deep samples instead of the flattened image the viewer shows, so a sample behind a transparent one can be picked. Turn on its picker button, then Ctrl + click a viewer: the Source's samples at the clicked pixel are read, and the one Sample Area names, Closest (smallest Z, the default) or Furthest (largest Z), gives its ID Channel value, divided by its alpha when Unpremult ID is on. That value sets ID in one undo step. A pixel with no samples, or a Source that is not deep there, changes nothing.

Operation combines the matte with each Output channel: Replace writes the matte, Union gives a + m - a m, Mask a m, Stencil a (1 - m), Out (1 - a) m, Min and Max the smaller and larger. Output defaults to deepMatte.alpha, a one-channel project layer, so the matte is kept apart from the colour. An Output layer the Source lacks is added to the output, starting at 0, and the matte is written into it; choosing New layer... in Output creates a project layer to write to. Set Output to rgb to write the matte into the colour instead. To see the matte, flatten with DeepToImage and view the deepMatte layer, or copy deepMatte.alpha into the colour with DeepShuffle. A, Z and ZBack are never changed. Unpremult, Mix, the Mask input and the Deep Mask apply as in the other deep colour nodes.

A missing or unset ID Channel shows an error and passes the Source through.
