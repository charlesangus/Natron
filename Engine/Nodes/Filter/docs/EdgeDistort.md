# EdgeDistort

Pulls the colour of a matte's edge outwards by distorting the image along the edge, so the pixels
just outside the matte take the colour and texture of the pixels just inside it. The displacement
follows the slope of the blurred matte, or the optional Vector input in its place. Where the matte
is flat, inside or outside it, nothing moves and the source is unchanged. The output alpha is
always the input's, and the output region is the input's grown by Amount.

Search tags: extend, edge extend, distort, edge distort.

## Stages

1. **Matte selection.** The Matte choice picks each pixel's matte value.
2. **Erode.** Erode shrinks the matte; negative values grow it. Threshold and Softness do not shape
   the matte the displacement follows, only the edge mask.
3. **Blur.** The eroded matte is blurred with a Gaussian whose size is Blur (sigma = Blur / 2.4),
   along the rows and then the columns, clamped to the region the node reads.
4. **Displacement.** The slope of the blurred matte, by central differences, scaled so that a hard
   edge gives a length of exactly Amount at its steepest, is each pixel's displacement, pointing
   towards the solid side. With the Vector input connected, the displacement is instead its red and
   green times Amount; a Vector with fewer than two channels reads 0. Either way the length is held
   to Amount, and a displacement that is not finite is 0.
5. **Plate.** The plate the warp reads is the straight source: the input's colour, unpremultiplied
   first when Source Premultiplied is on.
6. **Warp.** Each output pixel whose displacement is not 0 samples the plate at its own position
   plus the displacement with the Filter, as a coordinate map is resampled: the filter follows the
   displacement's rate of change, held to at most 4 times a pixel, and past the plate it reads
   black. A pixel whose displacement is 0 keeps its colour exactly, whatever the filter.
7. **Output.** The output colour is the warped colour, straight; with Premultiply Output on it is
   multiplied by the input's alpha.
8. **Edge mask.** The Edge Mask Layer, edge.mask by default, receives `alpha * (1 - w)`, where `w`
   is the solid weight Threshold and Softness give the eroded matte.

## Knobs

- **Matte** (default Source Alpha): the matte whose edge the image is distorted along. Options:
  None (nothing moves without the Vector input), Source Alpha, Source Inverted Alpha, Matte
  Luminance, Matte Inverted Luminance, Matte Alpha and Matte Inverted Alpha. The Matte options read
  the optional Matte input; luminance uses the working space's luma weights.
- **Source Premultiplied** (default off): check it when the input's colour is premultiplied, as a
  keyer outputs it. The colour is divided by the alpha (where that exceeds 1e-6) before the warp.
- **Threshold** (default 1): the matte value at or above which a pixel is solid in the edge mask,
  with Softness 0. It does not change the displacement.
- **Softness** (default 0): the width of the edge mask's ramp from clear to solid, centred on the
  Threshold. It does not change the displacement.
- **Erode** (default 0): pixels to shrink the matte by before it is blurred. Negative values grow
  it. Fractional values blend between whole pixels, and the size follows the render scale.
- **Amount** (default 10): the longest displacement, in pixels: how far a hard edge pulls its
  colour outwards, and with the Vector input the length a vector of length 1 moves a pixel. The
  output region grows by it. The size follows the render scale. 0 leaves the image unchanged.
- **Blur** (default 10): the size, in pixels, of the Gaussian the matte is blurred with before its
  slope is taken. A larger Blur moves pixels further from the edge, less steeply. The size follows
  the render scale. Unused with the Vector input.
- **Filter** (default Cubic): the filter the plate is sampled with at the displaced positions.
  Impulse reads whole pixels, so it keeps the grain exactly but can step; the sharper filters keep
  more detail and the softer ones blur it.
- **Clamp** (default off): keeps the filters that can overshoot within the values of the pixels they
  read, shown for those filters only.
- **Lobes** (default 4): the lobes of the Sinc filter, shown for that filter only.
- **Bicubic B** and **Bicubic C** (default 1/3 each): the parameters of the Bicubic filter, shown for
  that filter only.
- **Edge Mask Layer** (default edge.mask): the layer to write the edge mask to, produced the way
  Shuffle produces its output layer, or None for no mask. edge.mask is the layer EdgeDetail reads
  its mask from by default, so an EdgeDetail downstream restores the edge detail with no setup. The
  colour and alpha output do not depend on it.
- **Premultiply Output** (default off): multiply the warped colour by the input's alpha. Off, the
  output colour is straight.

The Vector input is optional: connected, its red and green set the displacement in place of the
matte's slope, and Blur is unused.

Mask and mix are the host's stages.

## Edge cases

- **Amount 0**: nothing moves; the output is the input, apart from the premultiply round trip.
- **Matte None**, or a Matte option with no Matte connected: the matte is flat, so nothing moves
  without the Vector input.
- **Flat regions**: inside or far outside the matte the slope is 0, so those pixels keep their
  colour exactly.
- **Vector input with one channel**: it reads 0, so nothing moves.
- **Positions past the source**: they read black, as the source is black past its region.
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the input through.
- **Tiles**: the blur and the slope run in the image's own coordinates over a region the tile grows
  by the node's reach, so a tiled render matches a whole-frame render exactly.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgeDistort (EdgeDistort) | resampling | `kTolerance` | GPU against CPU within 1e-4 relative for every filter, with and without the Vector input; the GPU warps in bands of rows; the edge mask plane renders on the CPU |

The CPU properties are in `Tests/Native/NativeEdgeDistort_Test.cpp`; the matte weights, shared with
the other fill nodes, are checked in `Tests/Native/NativeEdgeFillKit_Test.cpp`. The GPU parity is in
`Tests/Native/NativeEdgeDistortGpu_Test.cpp`, and the goldens in `Tests/Native/NativeGolden_Test.cpp`
(`EdgeDistort`, `EdgeDistortVector`).
