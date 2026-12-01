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

The knobs fill when the node renders, and show the values recorded for the current frame and
the current state of the node and everything upstream of it. They follow the timeline. After an
upstream change they read 0 until the node renders again, and undoing the change brings back
the values recorded before it, even when the render comes from the cache. Only the states most
recently shown or rendered are kept, so one left behind for hundreds of other frames or edits
reads 0 until it renders again. They are not saved with the project. Nothing is reported per pixel.

The counts describe the image the node rendered. A render at a reduced scale, such as in a
zoomed-out viewer, holds fewer pixels and so fewer samples. Once the node has rendered a frame at
full resolution, the knobs keep that frame's full-resolution values whatever scale it renders at
afterwards.
