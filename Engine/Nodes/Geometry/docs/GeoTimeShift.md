# GeoTimeShift

Tolerance: none recorded.

GeoTimeShift outputs its input geometry as it is at another frame. Use it to freeze geometry at one frame, to offset an animation in time, or to read a cached sequence at a different speed.

## Method

**Method** picks how the frame the input is read at is found:

- **By Frame** reads the input at **Frame**. Animate Frame to retime the input freely.
- **By Offset** reads the input at the current frame plus **Offset**. An offset of -1 outputs the input of the previous frame. This is the default, and with an offset of 0 the node passes its input through.
- **By Time** reads the input at **Time**, in seconds, converted to a frame with the project frame rate. Changing the project frame rate recomputes the node.

**Integer Frame** rounds the frame of By Frame and By Offset to the nearest whole frame, so the input is never read between frames. By Time always allows fractional frames.

## Clamping

**Clamp** holds a boundary frame outside a range, so the input is never read outside it:

- **None** never clamps.
- **Clamp to First** reads **Start Frame** for every frame before it.
- **Clamp to Last** reads **End Frame** for every frame after it.
- **Clamp to Both** does both.

With By Time the range is **Start Time** to **End Time**, in seconds. Clamping applies after Integer Frame rounding.
