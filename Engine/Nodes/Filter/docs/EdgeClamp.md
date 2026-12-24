# EdgeClamp

Fills the area a matte leaves clear with the colour of the nearest solid pixel: a hard clamp of
the edge colour outwards. A keyed plate's transparent areas take the colour of the nearest edge, so
later filtering and despill do not pull in black. Smoothing softens the seams where the colours of
two parts of the edge meet. The output alpha is always the input's.

Search tags: extend, edge extend, clamp, inpaint.

## Stages

1. **Matte selection.** The Matte choice picks each pixel's matte value.
2. **Erode.** Erode shrinks the matte before the threshold; negative values grow it.
3. **Threshold and softness weight.** The solid weight `w` ramps from 0 to 1 across
   [Threshold - Softness / 2, Threshold + Softness / 2]. With Softness 0 it is a step at Threshold.
4. **Nearest-seed fill.** The seeds are every pixel of positive weight (`w > 0`). Every pixel of
   the fill extent takes the straight colour of its nearest seed, found exactly by Euclidean
   distance (the lowest pixel index when two seeds are equally near), so a seed keeps its own
   colour and the colour clamped outwards is the nearest edge's, however far the pixel is from the
   matte; there is no reach limit. The CPU and the GPU find the same seed for every pixel.
5. **Smoothing.** With Smoothing above 0 the fill is blurred along its rows and then its columns.
   A pixel at distance `d` from its seed is blurred with a radius of `min(Smoothing, d) / sqrt(2)`
   by a Gaussian that falls to 0 at that radius, so the fill stays sharp next to the matte and the
   seams soften further out. The seeds themselves, at distance 0, are not blurred.
6. **Composite.** The output colour is `w * straight source + (1 - w) * fill`, so there is no hard
   line at the threshold. The straight source is the input's colour, unpremultiplied first when
   Source Premultiplied is on. With Premultiply Output on it is then multiplied by the input's alpha.
7. **Edge mask.** The Edge Mask Layer, edge.mask by default, receives `alpha * (1 - w)`, the part of
   the alpha the fill replaces.

## Knobs

- **Matte** (default Source Alpha): which pixels are solid. Options: None (every pixel is solid, so
  the colour passes through), Source Alpha, Source Inverted Alpha, Matte Luminance, Matte Inverted
  Luminance, Matte Alpha and Matte Inverted Alpha. The Matte options read the optional Matte input;
  luminance uses the working space's luma weights.
- **Source Premultiplied** (default off): check it when the input's colour is premultiplied, as a
  keyer outputs it. The colour is divided by the alpha (where that exceeds 1e-6) before the fill.
- **Threshold** (default 1): the matte value at or above which a pixel is solid, with Softness 0.
  1 keeps only the opaque core.
- **Softness** (default 0): the width of the ramp from clear to solid, centred on the Threshold.
  Partly solid pixels are seeds and keep their own colour in the fill.
- **Erode** (default 0): pixels to shrink the solid region by, before the Threshold. Negative values
  grow it. Fractional values blend between whole pixels, and the size follows the render scale. The
  erosion stops at the edge of the fill extent.
- **Smoothing** (default 0, in pixels): the largest blur radius of the fill, before the division by
  `sqrt(2)`. 0 is the hard clamp, bit for bit. The size follows the render scale.
- **Fill Extent** (default Source RoD): the region filled, which is the output's region. Source RoD
  is the source's region of definition. Source RoD And Format is that together with the project
  format; there the source's colour and alpha past its region are 0, so those pixels take the fill
  colour and an edge mask of 0.
- **Edge Mask Layer** (default edge.mask): the layer to write the edge mask to, produced the way
  Shuffle produces its output layer, or None for no mask. edge.mask is the layer EdgeDetail reads
  its mask from by default, so an EdgeDetail downstream restores the edge detail with no setup. The
  colour and alpha output do not depend on it.
- **Premultiply Output** (default off): multiply the filled colour by the input's alpha. Off, the
  output colour is straight.

Mask and mix are the host's stages.

## Edge cases

- **Nothing solid** (Erode past the whole matte, or a Threshold above every pixel): the replaced
  pixels are black, never NaN, and the render does not fail.
- **A Matte option with no Matte connected**: the matte is empty, so nothing is solid and the fill
  is black, with no error.
- **Matte None**: every pixel is solid; the colour passes through, apart from the premultiply
  round trip.
- **Equidistant seeds**: the seed of the lowest pixel index wins, on the CPU and the GPU alike.
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the input through.
- **Tiles**: the fill and its smoothing read the whole fill extent, so a tiled render matches a
  whole-frame render. Nothing is clamped.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgeClamp (EdgeClamp) | resampling | `kTolerance` | GPU against CPU, exact nearest-seed fill, smoothing within 1e-4; the edge mask plane renders on the CPU |

The CPU properties are in `Tests/Native/NativeEdgeClamp_Test.cpp`; the weights it fills from, shared with
the other fill nodes, are checked in `Tests/Native/NativeEdgeFillKit_Test.cpp`. The GPU parity is in `Tests/Native/NativeEdgeClampGpu_Test.cpp`.
