# RenderOutput

Tolerance: none recorded.

`RenderOutput` (`RenderOutput.h`, plugin id `RenderOutput`, version 1.0, group
Image) marks where a graph's results are, so a tool can attach a Reformat and a
Write after it. The image passes through unchanged: `route()` answers with
input 0, so the render path resolves straight to the input and the node costs
nothing.

- **Purpose.** `purpose` is a free string such as `web`, `print` or `client`. It
  is shown as the node's sublabel (`setSublabel()`), refreshed when the knob
  changes and when the node's knobs load. Several outputs may share a purpose.
- **Output settings.** `useOutputSettings` is off by default. While it is off
  every setting below is disabled and the caller supplies them. While it is on,
  the caller's (preset's) value wins for any field it sets, and the node's value
  applies only where the caller leaves the field unset; a node setting at its
  neutral value (`resize` none, `bitDepth` auto, colourspace Project default)
  is unset too, and the Write's own behaviour applies when nothing sets it:
  - `fileType`: the extensions of `OiioWriteSupport::writableExtensions()`, the
    same source the Write accepts, with `jpg` the default where it exists. The
    choice is saved by id, the extension.
  - `resize`: `none` (default), `longEdge`, `shortEdge`, `width`, `height`,
    `percent`; `resizeValue` (int, default 2048, at least 1) is the size in
    pixels or the percentage, and is enabled only while `resize` is not `none`.
  - `outputColourspace`: the `OcioSpaceKnobs` menu, with its `ocioContext`
    group and hidden config knobs. Project default, the first entry, stands for
    no choice: the caller's colourspace, if any, is used, and the Write keeps its
    own default when none is set. The context keys and values are copied
    to the Write. When neither sets a colourspace, a Write of a float file
    (EXR, float TIFF) takes the colourspace the config's file rules give its
    path, else the `scene_linear` role. When neither sets a colourspace and the
    caller asks for a viewer's display and view
    (`RenderOutputOverrides::viewTransform`, which a Stills Library export that
    matches the viewer sets), a Write of a display-referred file (8- to 16-bit
    integer samples, other than log DPX and Cineon) is set to Display and View
    with that display, view and look, so the file holds what the viewer shows.
    A scene-referred file (float, log) is never written through a view.
  - `bitDepth`: the Write's ids (`auto` default, `8i`, `10i`, `12i`, `16i`,
    `16f`, `32i`, `32f`, `64i`, `64f`).
  - `quality`: 0 to 100, default 90.
  - Pixels per inch and the ICC profile have no node setting. The attached
    Write keeps `embedProfile` on, so a JPEG, PNG or TIFF with integer samples
    embeds the built-in profile matching its colours. A display-referred file
    states `RenderOutputOverrides::pixelsPerInch` in `pixelsPerInch`,
    `kRenderOutputDefaultPixelsPerInch` (300) when the caller leaves it
    unset; a scene-referred file states none. A Stills Library export reports
    a file written without a profile, because none matches its colourspace or
    display, as a warning on its item (`PhotoExportJob::warnings()`, shown in
    the export summary), which does not fail the item.
  - `fileNameTemplate`: default `{stem}_{purpose}`; tokens `{stem}`, `{ext}`,
    `{purpose}`, `{take}`, `{version}`, `{date}`. The node stores the text; the
    code that attaches the Write expands it in one pass: token values are
    inserted literally with path separators replaced by `_`, an empty token
    removes one adjacent underscore only where it would leave two underscores touching or one at the start or end of the name, and other template text is kept. A template with a path
    separator, or a file type not in the writable list, is an error for that
    output, as is an unknown resize mode, a resize without a value of at least
    1, or a bit depth or colourspace the Write does not offer. These are
    checked before any node is created, so a refusal leaves the project
    untouched.
- **Evaluation.** No knob affects the image, so none re-evaluates the graph.
