# EdgePush

Extends the colour of a matte's solid pixels outwards, over the pixels the matte leaves clear or
partly clear. The output alpha is always the input's.

1. The straight colour is the input's colour, divided by its alpha (where that exceeds 1e-6) with
   Source Premultiplied on, or as it is with it off (the default), for a straight input.
2. The Matte choice picks each pixel's matte value: the source's alpha or its inverse (default
   Source Alpha), the luminance or alpha, or their inverses, of the optional Matte input, or None.
   The solid weight `w` ramps from 0 to 1 across [Threshold - Softness / 2, Threshold + Softness / 2];
   with Softness 0 (the default) it is 1 where the value is at least Threshold (default 1, the
   opaque core). Luminance uses the working space's luma weights. With None every pixel is solid;
   with a Matte option and no Matte connected nothing is solid. The running result starts as the
   straight colour times `w`, with an alpha of `w`.
3. Each of the `slices` slices (default 5) blurs the running result and merges the result over
   its blur, `a + b * (1 - alpha a)`, on all four channels. Slice `i` of `n` blurs at `i` times
   `size / sqrt(n (n + 1) (n + 0.5) / 3)`, so the slices' blurs add up to one of `size` (default
   10).
4. The extended colour is the result's colour divided by its grown alpha (where that exceeds
   1e-6): the straight colour on the solid pixels, the solid colour nearby elsewhere, and black
   past the slices' reach. The output colour is the extended colour, straight; with Premultiply
   Output on (off by default) it is multiplied by the input's alpha, a premultiplied image whose
   soft edges carry the extended colour.

The colour of the pixels below the threshold is discarded, so a contaminated soft edge takes the
solid colour nearby; Threshold 1 keeps only the opaque core's colour. Source Premultiplied on with
Premultiply Output on gives back a premultiplied input's opaque pixels unchanged and its
semi-transparent solid pixels within a rounding; off with off gives back a straight input's solid
pixels bit for bit.

The blurs are FIR Gaussians (Blur's "Gaussian (FIR)", standard deviation size / 2.4) that repeat
the nearest pixel outside the image, so the region of definition is the source's and nothing
spreads past the sum of the slices' radii. The node works on the four channels at once: with
fewer processed it passes the input through, as the OFX CImg EdgeExtend does. Size 0 passes the
input through unchanged. Mask and mix are the host's stages; the node does its own
unpremultiplication and premultiplication. Nothing is clamped.

EdgePush replaces the OFX CImg EdgeExtend, whose default IIR filter it does not offer: that
filter's tails spread colour indefinitely, and its documentation recommends FIR. Its ID,
`eu.cimg.EdgeExtend`, is retired (`Engine/OfxRetired/`): a project naming it gets the missing-plug-in
node.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgePush (EdgePush) | resampling | `kTolerance` | GPU against CPU, FIR Gaussian slices |

The CPU properties (solid pixels and alpha unchanged, the edge colour outside the box, the
kernels' reach, the premultiplied and straight round trips, the threshold, size 0 is the
identity) are in
`Tests/Native/NativeEdgePush_Test.cpp`; the GPU parity is in
`Tests/Native/NativeEdgePushGpu_Test.cpp`.
