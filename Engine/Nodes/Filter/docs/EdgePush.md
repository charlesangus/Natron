# EdgePush

Fills the area a matte leaves clear with the colour of the nearest solid pixels. A keyed plate's
transparent areas take the colour of the nearest edge, so later filtering and despill do not pull
in black. The output alpha is always the input's.

Search tags: extend, edge extend, push, nearest, fill.

## Stages

1. **Matte selection.** The Matte choice picks each pixel's matte value.
2. **Erode.** Erode shrinks the matte before the threshold; negative values grow it.
3. **Threshold and softness weight.** The solid weight `w` ramps from 0 to 1 across
   [Threshold - Softness / 2, Threshold + Softness / 2]. With Softness 0 it is a step at Threshold.
4. **Edge fill.** The seeds are the solid pixels (`w > 0`) that are, or touch, a pixel of less than
   full weight: the boundary of the solid region. Every pixel of the fill extent takes the straight
   colour of its nearest seed, found exactly by Euclidean distance (the lowest pixel index when two seeds are equally near), so the colour pushed out is the nearest
   edge's own, however far the pixel is from the matte; there is no reach limit and nothing inside
   the solid region feeds the fill. The result is then blurred by a box whose half-width is a
   quarter of the pixel's distance to its seed, so where the nearest edges of two different colours
   meet the seam is crisp close to the matte and wider, about half the distance, the further out it lies.
5. **Composite.** The output colour is `w * straight source + (1 - w) * fill`, so there is no hard
   line at the threshold. The straight source is the input's colour, unpremultiplied first when
   Source Premultiplied is on. With Premultiply Output on it is then multiplied by the input's alpha.
6. **Edge mask.** The Edge Mask Layer, edge.mask by default, receives `alpha * (1 - w)`, the part of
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
- **Erode** (default 0): pixels to shrink the solid region by, before the Threshold. Negative values
  grow it. Fractional values blend between whole pixels, and the size follows the render scale. The
  erosion stops at the edge of the fill extent: a solid region that touches it, such as an opaque
  plate filling its own region, is not shrunk from that side.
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
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the input through.
- **Tiles**: the fill reads the whole fill extent, so a tiled render matches a whole-frame render.
  Nothing is clamped.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgePush (EdgePush) | resampling | `kTolerance` | GPU against CPU, exact nearest-edge fill and the edge mask plane, read from the source and Matte colour layers |

The CPU properties are in `Tests/Native/NativeEdgePush_Test.cpp` and `Tests/Native/NativeEdgeFillKit_Test.cpp`;
the GPU parity is in `Tests/Native/NativeEdgePushGpu_Test.cpp`.
