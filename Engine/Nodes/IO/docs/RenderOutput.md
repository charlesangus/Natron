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
  every setting below is disabled and the caller supplies them. While it is on:
  - `fileType`: the extensions of `OiioWriteSupport::writableExtensions()`, the
    same source the Write accepts, with `jpg` the default where it exists. The
    choice is saved by id, the extension.
  - `resize`: `none` (default), `longEdge`, `shortEdge`, `width`, `height`,
    `percent`; `resizeValue` (int, default 2048, at least 1) is the size in
    pixels or the percentage, and is enabled only while `resize` is not `none`.
  - `outputColourspace`: the `OcioSpaceKnobs` menu, with its `ocioContext`
    group and hidden config knobs. Project default, the first entry, stands for
    no choice, so the Write keeps its own default.
  - `bitDepth`: the Write's ids (`auto` default, `8i`, `10i`, `12i`, `16i`,
    `16f`, `32i`, `32f`, `64i`, `64f`).
  - `quality`: 0 to 100, default 90.
  - `fileNameTemplate`: default `{stem}_{purpose}`; tokens `{stem}`, `{ext}`,
    `{purpose}`, `{take}`, `{version}`, `{date}`. The node stores the text; the
    code that attaches the Write expands it.
- **Evaluation.** No knob affects the image, so none re-evaluates the graph.
