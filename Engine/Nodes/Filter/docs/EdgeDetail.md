# EdgeDetail

Restores the fine detail an edge extension smoothed away. The high frequencies of the Original, the
image before the edge was extended, are added back to the Source under a mask, so the pixels an
extension node filled in regain the grain and texture of the plate around them. The output alpha is
always the Source's.

Search tags: extend, edge extend, detail, grain, high pass, restore.

## Stages

1. **Straight colour.** The Source's colour, and the Original's, are unpremultiplied first when
   Source Premultiplied or Original Premultiplied is on. The colour is divided by the alpha where
   that exceeds 1e-6.
2. **Detail.** The detail is `Original - Gaussian(Original, Size)` for each colour channel: what a
   blur of the Original removes. The Gaussian is the Blur node's FIR Gaussian, clamped to the
   region the node reads. The size is in pixels at the render scale; along x it is also divided by
   the pixel aspect ratio.
3. **Mask.** Mask Source picks the mask the detail is added under, as a value from 0 to 1.
4. **Composite.** Each colour channel of the output is `Source + Amount x detail x mask`, in
   straight colour. Where the Original's region does not reach, no detail is added.
5. **Output.** The output colour is straight; with Premultiply Output on it is multiplied by the
   Source's alpha.

## Inputs

- **Source**: the extended image the detail is added to.
- **Original**: the image before the edge was extended, whose detail is restored. Optional;
  without it the Source passes through.
- **Mask**: read by Mask Alpha and Mask Luminance. Optional.

## Knobs

- **Amount** (default 1): how much of the Original's detail is added back. 1 restores it as it was,
  0 leaves the Source unchanged.
- **Size** (default 2): the size, in pixels, of the Gaussian the Original is blurred with. A larger
  Size restores coarser detail. The size follows the render scale.
- **Mask Source** (default Source Layer): where the mask comes from. Source Layer reads the Mask
  Layer channel of the Source, so an edge extension node that writes its edge mask needs no extra
  connection. Mask Alpha reads the alpha of the Mask input and Mask Luminance its luminance, using
  the working space's luma weights.
- **Mask Layer** (default edge.mask): the channel of the Source that Source Layer reads. It is the
  layer an edge extension node writes its edge mask to by default, so an edge extension node with
  its defaults, wired into Source, with the image before it wired into Original, restores the
  detail with no setup.
- **Source Premultiplied** (default off): check it when the Source's colour is premultiplied by its
  alpha, as a keyer outputs it; it is then unpremultiplied before the detail is added.
- **Original Premultiplied** (default off): the same for the Original.
- **Premultiply Output** (default off): multiply the output colour by the Source's alpha. Off, the
  output colour is straight.

The node has no Mix and no host mask: the Mask input is read only by Mask Alpha and Mask Luminance.

## Edge cases

- **Amount 0**: the Source passes through unchanged, bit for bit; the premultiply options are
  ignored, as in the other cases where the Source passes through.
- **No Original connected**: the Source passes through.
- **Mask Layer missing from the Source**, with Source Layer chosen: the Source passes through.
- **Mask input disconnected**, with Mask Alpha or Mask Luminance chosen: the Source passes through.
- **Outside the Original's region**: no detail is added. Inside it, near its edge, the Gaussian
  repeats the edge pixels past it.
- **Channels**: the node needs the red, green, blue and alpha channels. With fewer processed it
  passes the Source through.
- **Tiles**: the Gaussian runs over a region the tile grows by its radius, so a tiled render
  matches a whole-frame render.

The colour planes render on the GPU while the Gaussian's radius is at most 512 pixels along each
axis; past that, and for any other plane, the node renders on the CPU.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| EdgeDetail (EdgeDetail) | resampling | `kTolerance` | GPU against CPU within 1e-4 relative, FIR Gaussian, for every Mask Source and premultiply option and with the Original's region offset from the Source's; other planes render on the CPU |

The CPU properties are in `Tests/Native/NativeEdgeDetail_Test.cpp`, the GPU parity in
`Tests/Native/NativeEdgeDetailGpu_Test.cpp`, and the goldens in `Tests/Native/NativeGolden_Test.cpp`
(`EdgeDetail`, an EdgePush feeding the Source).
