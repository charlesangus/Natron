# EdgePushVector

Fills the area a matte leaves clear by pushing the edge's colour outward along the matte's normal,
a few pixels at a time. Each push follows the edge that the previous one grew, with the direction
taken again from the grown matte, so the colour follows the edge's curves and each side of a gap
keeps its own colour. The output alpha is always the input's.

Search tags: extend, edge extend, push, vector, directional fill.

## Stages

1. **Matte selection.** The Matte choice picks each pixel's matte value.
2. **Erode.** Erode shrinks the matte before the threshold; negative values grow it.
3. **Threshold and softness weight.** The solid weight `w` ramps from 0 to 1 across
   [Threshold - Softness / 2, Threshold + Softness / 2]. With Softness 0 it is a step at Threshold.
4. **Start.** A coverage `A` starts as `w`, and a colour `P` as `w` times the straight source.
5. **Iterations.** Iterations times, each step its own pass:
   1. The coverage is blurred by a Gaussian whose standard deviation is Matte Blur.
   2. Its central-difference gradient, which points towards the solid side, is taken.
   3. The gradient is blurred by a Gaussian whose standard deviation is Vector Blur and normalised
      into a direction.
   4. Every pixel whose coverage is below 1 averages `P` and `A` over `ceil(Length)` evenly spaced
      bilinear taps along the segment from its centre to Length pixels along the direction, and
      adds the averages under its own: `P += (1 - A) * average P` and `A += (1 - A) * average A`.
      A tap skips the pixels whose centres lie further than Length from the pushed pixel's, so a
      push never moves the colour further than Length. A pixel whose gradient is zero is not
      pushed.
6. **Fill.** The fill is `P / A` where `A` exceeds 1e-6, black elsewhere.
7. **Composite.** The output colour is `w * straight source + (1 - w) * fill`, so there is no hard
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
  grow it. Fractional values blend between whole pixels, and the size follows the render scale.
- **Length** (default 3): how far, at most, in pixels, each iteration pushes the colour. A push
  reads no pixel further than Length away, so a Length below 1 moves no colour, and a fractional
  Length moves it no further than Length. 0 pushes nothing.
- **Iterations** (default 5): how many pushes are made. The colour reaches at most Length times
  Iterations pixels from the edge (see Reach), and past that the fill is black. 0 leaves the fill
  black.
- **Matte Blur** (default 1): the standard deviation, in pixels, of the blur of the coverage before
  its gradient is taken. More smooths the direction around small details. 0 takes the gradient of
  the coverage itself.
- **Vector Blur** (default 1): the standard deviation, in pixels, of the blur of the gradient, which
  smooths how the directions turn from pixel to pixel. 0 leaves them as the gradient gives them.
- **Fill Extent** (default Source RoD): the output's region. Source RoD is the source's region of
  definition. Source RoD And Format is that together with the project format; there the source's
  colour and alpha past its region are 0, so those pixels take the fill and an edge mask of 0. It
  only bounds the region: the fill of a pixel reads within its reach, whatever the extent.
- **Edge Mask Layer** (default edge.mask): the layer to write the edge mask to, produced the way
  Shuffle produces its output layer, or None for no mask. edge.mask is the layer EdgeDetail reads
  its mask from by default, so an EdgeDetail downstream restores the edge detail with no setup. The
  colour and alpha output do not depend on it.
- **Premultiply Output** (default off): multiply the filled colour by the input's alpha. Off, the
  output colour is straight.

Length, Matte Blur, Vector Blur and Erode follow the render scale. Mask and mix are the host's
stages.

## Reach

A pixel's fill reads the source within its reach: the erosion, then for each iteration Length
rounded up, plus one pixel, three times each blur's standard deviation, and one pixel for the
gradient. With Length 0 no iteration runs, and the reach is the erosion alone. The source and the Matte are read over the rendered window grown by the reach, so a
tiled render matches a whole-frame render bit for bit.

The colour moves at most Length a push, since no push reads further, so it stops within Length
times Iterations of the edge. A push also reaches a pixel only where the blurred coverage has a
slope, which ends about three times Matte Blur plus three times Vector Blur plus one pixel past
the pixels already covered. With a Length longer than that, a push stops short of Length; with the
defaults it does not. With both blurs 0 the slope ends one pixel past the covered pixels, so the
colour moves about one pixel an iteration whatever the Length. With Length 0, or below 1, no
colour moves.

## Edge cases

- **Nothing solid** (Erode past the whole matte, or a Threshold above every pixel): the replaced
  pixels are black, never NaN, and the render does not fail.
- **A Matte option with no Matte connected**: the matte is empty, so nothing is solid and the fill
  is black, with no error.
- **Matte None**: every pixel is solid; the colour passes through, apart from the premultiply
  round trip.
- **A flat coverage** (a uniform weight, the middle of a symmetric gap, a pixel far from any
  edge): the gradient is zero, so the pixel is not pushed in that iteration, never NaN.
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the input through.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgePushVector (EdgePushVector) | filter | `kTolerance` | GPU against CPU within 1e-4 relative; each iteration's blurs, gradient and push are dispatches of their own on the device; the edge mask plane, and an erosion past the GPU's radius, render on the CPU |

The CPU properties are in `Tests/Native/NativeEdgePushVector_Test.cpp`; the weights it fills from,
shared with the other fill nodes, are checked in `Tests/Native/NativeEdgeFillKit_Test.cpp`. The GPU
parity is in `Tests/Native/NativeEdgePushVectorGpu_Test.cpp`.
