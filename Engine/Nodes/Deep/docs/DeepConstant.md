# DeepConstant

Tolerance: none recorded.

## Behaviour

DeepConstant generates **Samples** volumetric samples per pixel over the format, evenly spanning
**Front** to **Back** in depth. The first sample takes **Color Front** and the last takes exactly
**Color Back**, with the samples between interpolated. No alpha floor is applied, so a
transparent colour gives fully transparent samples. When Back is in front of Front, each
sample's depths are swapped so that every sample still runs from its front to its back.

**Split Alpha Mode** sets how a colour is shared among the samples of a pixel:

- **Uniform** gives each sample the colour as is.
- **Additive** divides it by the sample count, so the samples' values sum to it.
- **Multiplicative** gives each sample the alpha that, composited Samples times over itself,
  covers as much as the colour's alpha, with the other channels scaled with it, so the
  flattened pixel is the colour.
