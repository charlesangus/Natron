# StillsCrop

A crop for photographs, ported from darktable's crop module with the straightening and automatic
cropping of its clipping module and its composition guides. It straightens the picture, frames it
with margins and an aspect ratio, and outputs exactly the crop: the output format is the crop box,
with its bottom-left corner at (0, 0) and the source's pixel aspect ratio.

The node shares the resampling Filter list and its Lobes, Bicubic B and Bicubic C controls; see
[Transform](Transform.md). At the defaults (no rotation, no margins, Original aspect) the output is
the input pixels exactly, with no resampling.

## Straighten

`rotation` turns the picture about the centre of the source format, in degrees. Positive angles
turn it counter-clockwise, the same sign as the angle darktable displays.

`autoCrop` on shrinks the crop about the picture's centre until no empty corner of the rotated
picture shows, as darktable's automatic crop does. Off, the crop frames the whole rotated picture
and the corners outside it are transparent black.

## Frame

The four margins, `marginLeft`, `marginRight`, `marginTop` and `marginBottom`, cut that percentage
of the straightened picture's width or height away on their side. Because they are percentages, a
crop copied to an image of another size cuts the same proportions. Margins that meet or cross are
clamped so the crop keeps at least one pixel each way.

`aspect` sets the crop's ratio of width to height:

- **Free** keeps the box the margins give.
- **Original** is the source's ratio.
- **1:1**, **4:5**, **3:2** and **16:9** are the common print and screen ratios.
- **Custom** uses the two numbers of `customAspect`; their order does not matter.

With any aspect but Free, the crop is the largest box of that ratio centred inside the margins.

`orientation` decides whether the crop is wider than tall. **Auto** follows the straightened
picture, so a quarter turn of a landscape photograph gives a portrait crop. **Landscape** and
**Portrait** force it. `swapOrientation` switches between the two in one undo step.

`resetCrop` sets the margins and the rotation back to 0 in one undo step.

## Guides

`guides` picks the composition guides drawn inside the crop in the viewer: Grid, Rule Of Thirds,
Metering, Perspective, Diagonal Method, Harmonious Triangles, Golden Sections, Golden Spiral, Golden
Spiral Sections, or Golden Mean (all the golden guides together). `guidesFlip` mirrors the harmonious
triangles and the golden guides horizontally, vertically or both. With Grid, `gridHorizontal` and
`gridVertical` set the number of lines each way and `gridSubdivisions` the fainter lines between
them. The guides are drawn only; they never change the render.

## In the viewer

With the settings panel open, the viewer draws the crop frame with a handle on each corner and
edge, and the guides inside it. Nothing is drawn into the image. When the viewer shows this node or
a node after it, the frame sits on the output's edges; when it shows a node before it, the frame is
drawn turned over the source, where the crop will cut.

`showContext`, the Show Context button of the viewer toolbar, is on by default. While the settings
panel is open, this node gives the viewer the whole straightened picture instead of the crop, and
the viewer darkens what lies outside the frame. The picture then stays still while the frame moves
over it. Turn it off to see the final crop on its own. Show Context only changes what the viewer
shows while the panel is open; the colour picker reads what the viewer shows. Everything else,
Writes and exports included, gets the crop even while the panel is open, as does the viewer once
the panel is closed.

The Crop tool of the viewer toolbar edits the crop as darktable does:

- Drag a corner or an edge to resize the crop. With an aspect other than Free the ratio is kept: a
  corner keeps the opposite corner in place, an edge keeps the opposite edge and grows the crop
  about its centre the other way. Hold Shift to keep the ratio and the centre whatever the aspect.
  The side or corner held still does not move during the drag, and the dragged edge follows the
  pen, snapping to whole output pixels.
- Drag inside the crop to move it. Shift keeps it from moving sideways, Ctrl from moving up or
  down.
- Drag outside the crop to turn the picture about its centre.
- Press X to swap landscape and portrait.

While a drag lasts the crop's size shows as "W x H (ratio)". The Straighten tool draws a line:
draw it along something that should be level or plumb, and on release `rotation` straightens it.
Each drag, and each X, is one undo step.

## Project format

`setsProjectFormat` on keeps the project format equal to the node's output format: after a knob
change (undo and Python included), when a drag in the viewer ends, with a new input, after a project
load, and when the source's format changes, once the viewer or a render reads the node again. A
source whose format is the project's, as that of a Read with no readable image is, never sets it,
since each change would crop it again. A format that is set by hand stays until the crop's changes.
Turn it on for one node only; when several have it on, the last one to change wins.

A size the project's format list does not have yet is added to it, in place of the one the crop
added before, so the list never fills with sizes the crop went through. A size that is selected in
another node's format choice, or that was in the list already, stays.

## In a photo take

A new photo take puts a StillsCrop with `setsProjectFormat` off before its RenderOutput:
after the develop bake for a raw image, straight after the StillsOrient for any other. The node keeps its
default name. The take's project format is the upright size the picture has before the crop (the output of
the take's StillsOrient), so cropping or straightening it changes the viewer, thumbnails
and exports and leaves the project format alone. Paste Develop copies the
crop with the rest of the take; its margins are percentages, so they apply in proportion to a picture
of another size, and each pasted take is saved with the project format its own picture gives it. So is a take
made from a template.
