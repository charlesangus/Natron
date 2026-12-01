# DeepTransform

Tolerance: none recorded.

## Behaviour

DeepTransform translates, rotates, scales and skews a deep image about Center, and keeps every
sample at its own depth. Flattening the output gives the same transform of the flattened input,
filtered with the chosen Filter. The controls match the 2D Transform node's:

- **Translate**, **Rotate** (degrees), **Scale**, **Skew X**, **Skew Y** and **Skew Order**
  build the transform about **Center**. **Reset Center** moves Center to the middle of the
  Source's region of definition and changes Translate so that the image does not move. Center
  follows the Source on connection until it is edited.
- **Transform Amount** blends from no transform (0) to the full one (1).
- **Invert** applies the inverse transform.
- **Motion Blur**, **Directional Blur**, **Shutter**, **Shutter Offset** and **Shutter Custom
  Offset** work as on Transform. Motion Blur 0 turns all of them off.

The output's region of definition is the transformed Source region. A transform that leaves the
image unchanged passes the Source through untouched.

## Subpixel precision, depth and coverage

- **Subpixel precision.** Translations, rotations and scales that do not land on whole pixels
  are honoured exactly. Each output pixel gathers the Source pixels its filter footprint covers,
  weighted by the part of the footprint on each, and Supersampling sets how finely the Box
  filter measures that part.
- **Sample depth.** Depth is never transformed or interpolated. Each gathered sample keeps its
  own depth range, and the weight only scales what it contributes.
- **Coverage.** The weights of one output pixel sum to the share of its footprint the image
  covers, so the transformed image flattens to the transform of the flattened Source. A pixel
  on the edge of the transformed image is partly transparent rather than darker.

## Filters

Each output pixel is mapped back into the Source through the inverse transform. The filter turns
that into a weight for each Source pixel it lands on. Samples are never interpolated: each keeps
its depth, and the weight only scales what it contributes.

- **Impulse** takes the Source pixel under the output pixel's centre.
- **Box** (the default) spreads a grid of points over the output pixel, Supersampling points
  along each axis, and weights each Source pixel by the share of points landing in it. When the
  transform shrinks the image, the grid grows by the shrink factor so that the points stay at
  least Supersampling per Source pixel.
- **Bilinear** takes the four Source pixels around the point the output pixel's centre maps to,
  with bilinear weights.

Filters with negative lobes are not offered: a negative contribution has no meaning for a deep
sample.

With Motion Blur, the weights are averaged over 40 x Motion Blur transforms spread evenly over
the shutter (or along the transform, with Directional Blur). Every output pixel uses the same
transforms, so the gathered sample count grows with the motion's length rather than with noise.

## How samples are merged

An output pixel whose weight goes, in full, to one Source pixel gets that pixel's samples
unchanged. With the Box filter, the identity, whole-pixel translations and quarter turns about
a pixel corner move every sample exactly. Away from the edges of the image, so do whole-number
scales and other transforms that keep each output pixel inside a single Source pixel.

Every other output pixel gathers contributions:

1. Each Source pixel it reads is tidied, and its samples are turned into contributions. A
   sample's contribution is its premultiplied channels times the transmittance of the samples
   in front of it, times the Source pixel's weight.
2. Volumetric samples are cut wherever another gathered sample starts or ends. Each piece takes
   the share of the sample's contribution that its depth range accounts for.
3. Samples covering exactly the same depth range are summed into one, and samples that
   contribute nothing are dropped.
4. The contributions are turned back into samples, front to back. Each sample's alpha is its
   alpha contribution divided by the transmittance left in front of it, and its other channels
   are divided the same way.

Contributions add up where "over" does not. So the output pixel flattens to the weighted sum of
the Source pixels' flattened values, and the output is tidy. Edge pixels the transformed image
only partly covers gather less than full weight, and are partly transparent.

## Cost

An output pixel costs in proportion to what it gathers. With the Box filter, a transform that
shrinks the image by a factor s spreads (s x Supersampling)² points over each output pixel, and
gathers the samples of about s² Source pixels. Volumetric samples whose depth ranges overlap are
cut against each other, so a pixel gathering n overlapping volumetric samples can take work
proportional to n², though it never outputs more than about 2n samples. Nothing caps this: a
strong shrink of a dense volumetric render is slow, and stays cancellable.
