# CurveNetLayerMix

Tolerance: none recorded.

Layer Mix mixes layers of curves onto a base curve by weight, each layer replacing or adding to what is below it, with mute and solo per layer.

It has eight inputs, **in** and **in1** to **in7**. The node starts with in and in1; the others are revealed through Show Port, and an input takes its place by its port name, whatever the order the ports were shown in. The in input holds the base curves, and in<n> is layer n.

Each base curve in Scope is mixed with the curve of the same name in each layer that has one. Layer 1 is mixed onto the base first and each later layer on top of the result. The layer curves are read at the base curve's sample frames, and the output keeps the base curve's frame range, sample rate and settings. Layer curves that the base does not have take no part, and base curves outside Scope pass through unchanged and in their place.

## Controls

**Scope** picks the base curves to mix, by name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` matches every curve.

**Active Layer** is the layer being worked on, kept with the node; it does not change the result. The default is 1.

**Layer Count** is how many layers have controls, from 0 to 7. The default is 1. Each layer's controls sit in a group called Layer1, Layer2 and so on, and layer n mixes the in<n> input. A connected layer input past Layer Count takes no part, with a warning.

**Name** is a name for the layer, to tell the layers apart. The default is layer1, layer2 and so on. It does not change the result.

**Weight** is how much of the layer is mixed in. The default is 1. It can be animated, linked or driven by an expression, and is read at every sample frame of each base curve. A weight of 0 leaves the curve below exactly as it is.

**Mode** is how the layer is mixed with what is below it. Override (the default) gives (1 - Weight) times the value below plus Weight times the layer, so a weight of 1 gives the layer's value exactly. Add gives the value below plus Weight times the layer.

**Mute** leaves the layer out of the mix, even when it is soloed. Off by default.

**Solo**, when on for any layer that is not muted, mixes only the soloed layers. Off by default.

Scope, Active Layer, Name, Mode, Mute and Solo cannot be animated.

## Errors

None of its own; the errors of the inputs, and of a Weight expression that fails.

## Curve controls

**Interpolation**, **Extend Left**, **Extend Right**, **Use Default Value** and **Default Value** are on the Curve page. Interpolation, Extend Left and Extend Right default to From Input, which keeps each base curve's own; any other choice replaces it on the mixed curves. **Use Default Value** gives the mixed curves **Default Value** as their default value instead of the base curve's. Curves outside Scope pass through as they are.
