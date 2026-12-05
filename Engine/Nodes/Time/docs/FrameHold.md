# FrameHold

Holds an input frame. With `increment` 0 every output frame shows input frame `firstFrame`. With
an increment `n`, output frame `t` shows `firstFrame + floor((t - firstFrame) / n) * n`: every
multiple of `n` past `firstFrame` is held for the `n` frames from it. The node
only routes and is the identity of its input at the held time.

With `roundingMode` Whole Frames the held time is rounded down to a whole frame; Fractional keeps
a fractional `firstFrame`. `setToCurrentFrame` copies the timeline's current frame into
`firstFrame`. The output frame range is the input's. Unconnected, the output is black.

The input can be an image, a deep image, raw data or geometry (VDB volumes included); the output is the
same kind, held the same way. A USD scene is refused: connecting one is refused, and a scene that
reaches the input through other nodes puts FrameHold in error.

| Parameter | Default | Meaning |
|---|---|---|
| `roundingMode` | Whole Frames | Whole Frames rounds the held time down; Fractional keeps it |
| `firstFrame` | 1 | The frame held, or the first of the held frames with an increment |
| `setToCurrentFrame` | (button) | Set `firstFrame` to the current frame |
| `increment` | 0 | Hold every `increment`-th frame for `increment` frames; 0 holds one frame |

## Overlays

A node's overlay (handles, curves, shapes) is drawn in the viewer for nodes downstream of, or off,
the viewed node and for sibling nodes on other branches off the render path. The overlay is mapped through
the transforms between the node and the viewer, so it lines up with the viewed image. The viewer's
Map Sibling Overlays toggle (`Shift+O`) turns the mapping of sibling overlays off; they are then
drawn in their own space.

A FrameHold between an overlay's node and the viewer hides that overlay except on the held frame,
where it is drawn normally and is editable. A node that offsets or retimes time instead makes the
overlay show another frame of its node than the one being viewed. Such a retimed overlay is drawn
dimmed and is not editable: handles do not respond to drags, clicks or double-clicks.

An overlay also bends through the warps between its node and the viewed node: a LensDistortion,
an STMap, a SplineWarp or any other node that moves pixels non-linearly. Curves and shapes are drawn
along the warped image, so a Roto edge stays on the matte edge the viewer shows; handles and
points follow their position but keep their on-screen size. The mapping runs off the interface
thread, so after a change to a warp the overlay may draw through the part of the chain that is
ready and show a yellow "Overlay mapping pending" note at the bottom left of the viewer until the
mapping lands. Editing works through the warp too: a handle stays under the pen while it is
dragged, and its hit area stays the same size on screen even where the warp compresses the image.
A pen position outside the area the warp covers holds the last position inside it. Where a warp
folds the image over itself, the overlay folds with it.

A third-party OFX overlay cannot be drawn as geometry. Behind a non-linear warp it is drawn into a
texture, and the texture is bent through the warp, so its handles are placed approximately and
the viewer notes that the overlay is approximated. Pen events on it are mapped back through the
warp the same way.

An overlay follows an image onto 3D geometry as well: when the image is projected by USDProject3D
or bound to a mesh's UVs as a live texture, the overlay is drawn on those surfaces in the Viewer's
3D view and in the 2D view of any USDRender downstream, and its handles are editable in both.
Parts hidden behind other geometry are drawn faint rather than left out.

Port audit (every OFX and Nuke control):

| OFX (net.sf.openfx.FrameHold) | Nuke (FrameHold) | Natron knob | Default | Status |
|---|---|---|---|---|
| `firstFrame` (default 0) | `firstFrame` (default 1) | `firstFrame` | 1 | mapped, Nuke's default |
| `increment` | `increment` | `increment` | 0 | mapped; at least 0 (OFX's negative increment is dropped) |
| (none) | `setToCurrentFrame` | `setToCurrentFrame` | | mapped |
| (none) | `rounding_mode` | `roundingMode` | Whole Frames | mapped |
| sublabel (secret) | (none) | (none) | | N/A: host label detail |
| (none) | path mask (3D scene paths) | (none) | | N/A: no 3D scene graph on this input |

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| FrameHold (FrameHold) | exact | (route checks, golden bit-for-bit) | Routes only; pixels are the input's |
