# EdgeSmear

Fills the area a matte leaves clear with pixels moved out from the nearest solid edge. Where a
colour fill averages the edge's colours, the smear copies the edge pixels themselves, so the grain
and texture of the plate carry into the filled area. The grain is kept most closely next to the
matte and less further out, where the positions spread; how much depends on the Filter. The output
alpha is always the input's.

Search tags: extend, edge extend, smear, nearest, fill.

## Stages

1. **Matte selection.** The Matte choice picks each pixel's matte value.
2. **Erode.** Erode shrinks the matte before the threshold; negative values grow it.
3. **Threshold and softness weight.** The solid weight `w` ramps from 0 to 1 across
   [Threshold - Softness / 2, Threshold + Softness / 2]. With Softness 0 it is a step at Threshold.
4. **Coordinate fill.** EdgePush's fill runs over the pixels' own coordinates: every pixel that is
   not solid takes the coordinates of its nearest seed, found exactly by Euclidean distance (the
   lowest pixel index when two seeds are equally near), and the coordinates are blurred along the
   rows and then the columns by a box whose half-width grows with the distance to the seed, as
   EdgePush blurs its colours. The positions are exact next to the matte and spread further out.
5. **Clean plate.** The plate the smear reads is the straight source where the pixel is solid,
   EdgePush's colour fill where it is clear, and `w * straight source + (1 - w) * colour fill`
   between, so a position that lands on a pixel that is not solid reads the colour fill there and
   no clear pixel's colour is smeared.
6. **Resample.** Every pixel that is not fully solid reads the clean plate at its position with the
   Filter, as a coordinate map is resampled: the position is clamped to the fill extent and the
   filter follows the positions' rate of change. A solid pixel keeps its colour.
7. **Composite.** The output colour is `w * straight source + (1 - w) * smear`, so there is no hard
   line at the threshold. The straight source is the input's colour, unpremultiplied first when
   Source Premultiplied is on. With Premultiply Output on it is then multiplied by the input's alpha.
8. **Edge mask.** The Edge Mask Layer, edge.mask by default, receives `alpha * (1 - w)`, the part of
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
  erosion stops at the edge of the fill extent.
- **Filter** (default Cubic): the filter the clean plate is resampled with. Cubic is exact at a
  pixel's centre, so the smear next to the matte copies the edge pixels, and softens the grain
  further out. Impulse reads whole pixels everywhere, so it keeps the grain exactly, but the smear
  can step where neighbouring positions jump between pixels. The sharper filters keep more detail
  where the positions spread and the softer ones blur it.
- **Clamp** (default off): keeps the filters that can overshoot within the values of the pixels they
  read, shown for those filters only.
- **Lobes** (default 4): the lobes of the Sinc filter, shown for that filter only.
- **Bicubic B** and **Bicubic C** (default 1/3 each): the parameters of the Bicubic filter, shown for
  that filter only.
- **Fill Extent** (default Source RoD): the region filled, which is the output's region. Source RoD
  is the source's region of definition. Source RoD And Format is that together with the project
  format; there the source's colour and alpha past its region are 0, so those pixels take the smear
  and an edge mask of 0.
- **Edge Mask Layer** (default edge.mask): the layer to write the edge mask to, produced the way
  Shuffle produces its output layer, or None for no mask. edge.mask is the layer EdgeDetail reads
  its mask from by default, so an EdgeDetail downstream restores the edge detail with no setup. The
  colour and alpha output do not depend on it.
- **Premultiply Output** (default off): multiply the smeared colour by the input's alpha. Off, the
  output colour is straight.

Mask and mix are the host's stages.

## Edge cases

- **Nothing solid** (Erode past the whole matte, or a Threshold above every pixel): the replaced
  pixels are black, never NaN, and the render does not fail.
- **A Matte option with no Matte connected**: the matte is empty, so nothing is solid and the smear
  is black, with no error.
- **Matte None**: every pixel is solid; the colour passes through, apart from the premultiply
  round trip.
- **Positions past the extent**: a position is clamped to the fill extent, so the filter never reads
  outside the plate.
- **Draft renders** use the chosen Filter as well, so the CPU and the GPU agree in every mode.
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the input through.
- **Tiles**: the smear reads the whole fill extent, so a tiled render matches a whole-frame render.
  A tile's positions are never cut to the tile; only the clamp to the fill extent applies.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgeSmear (EdgeSmear) | resampling | `kTolerance` | GPU against CPU within 1e-4 for every filter; the GPU resamples only the output's part of the extent, in bands of rows; the edge mask plane renders on the CPU |

The CPU properties are in `Tests/Native/NativeEdgeSmear_Test.cpp`; the weights it fills from, shared with
the other fill nodes, are checked in `Tests/Native/NativeEdgeFillKit_Test.cpp`. The GPU parity is in `Tests/Native/NativeEdgeSmearGpu_Test.cpp`.
