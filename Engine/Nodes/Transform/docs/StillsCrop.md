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

## Project format

`setsProjectFormat` on keeps the project format equal to the node's output format: after a knob
change (undo and Python included), a new input and a project load. The node needs a source for
this, and the source should have its own format (a Read does): a source that takes the project
format would shrink with each change. Turn it on for one node only; when several have it on, the
last one to change wins.
