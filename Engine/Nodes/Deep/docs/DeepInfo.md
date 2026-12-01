# DeepInfo

Tolerance: none recorded.

## Behaviour

DeepInfo passes a deep image through unchanged and reports statistics of the whole image at the
current frame in read-only knobs:

- **Min Z** is the smallest Z of any sample.
- **Max ZBack** is the largest ZBack of any sample. A sample with no usable ZBack counts at its
  Z.
- **Total Samples** is the number of samples in the image.
- **Max Samples Per Pixel** is the most samples any one pixel holds.
- **Layers** and **Channels** list what the Source presents and what its samples hold, Z and
  ZBack included.

Samples whose depths are not finite are left out of the depth range. An image without samples
reports 0 for both depths.

The statistics cover the whole Source, whatever part of the output is being rendered. The node
asks its Source for its full region of definition, so it costs one scan of the depth channels
and the sample counts, and the output shares the Source's storage.

## When the values update

The knobs fill when the node renders, and show the values recorded for the current frame. They
follow the timeline, and an upstream change clears what was recorded and refills on the next
render. They are not saved with the project. Nothing is reported per pixel.
