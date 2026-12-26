# StillsOrient

Turns a photograph upright: quarter turns and mirrors only, as an exact remap of whole pixels with
no filtering. A quarter or three-quarter turn swaps the width and height of the output format and
of the region of definition, and inverts the pixel aspect ratio, so a non-square pixel keeps its
shape on screen.

## Mode

`mode` chooses where the orientation comes from:

- **Auto (from metadata)**, the default, reads the EXIF Orientation of the photograph upstream
  (`exif/Orientation`, which the Read gives for camera raw files and for images read through
  OpenImageIO) and undoes the camera's turn. Without that value, or with one outside 1 to 8, the
  image passes through unchanged. The manual controls have no effect in this mode.
- **Manual** applies `rotation`, then `flipHorizontal`, then `flipVertical`.

The Read never turns the pixels itself, so the orientation is applied once, here.

| EXIF Orientation | What Auto does |
|---|---|
| 1 | nothing |
| 2 | flip horizontal |
| 3 | turn 180 degrees |
| 4 | flip vertical |
| 5 | turn 90 degrees clockwise, then flip horizontal |
| 6 | turn 90 degrees clockwise |
| 7 | turn 270 degrees clockwise, then flip horizontal |
| 8 | turn 270 degrees clockwise |

## Manual controls

`rotation` turns the picture clockwise by **0**, **90 CW**, **180** or **270 CW**.
`flipHorizontal` mirrors the turned picture left to right, and `flipVertical` top to bottom.

## Output metadata

Once the pixels stand the way this node turned them, an `exif/Orientation` that came from
upstream is set to 1, so a file written downstream does not ask a viewer to turn it again.

## Transforms

StillsOrient does not concatenate. An upstream Transform, StillsCrop or LensCorrect renders with
its own filter first, and StillsOrient then moves its whole pixels. Overlays of upstream nodes
follow the turn in the viewer.

The node is part of the default raw take, right after the develop chain, before the bake Write, so the baked file holds upright pixels and `exif/Orientation` 1. In a take of a non-raw image it follows the Read, before StillsCrop.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| StillsOrient (StillsOrient) | exact | `ASSERT_EQ` per pixel | CPU against the index remap for all eight EXIF values |
