# CurveNetImageSample

Tolerance: none recorded.

Image Sample turns an image into curves. Name an image node, and the curves follow its output over time: the value of one pixel, or the mean, minimum or maximum of a region, at every sample frame. Use it to drive parameters from a plate, such as matching a grade to the flicker of a light or a position to a bright spot.

It has no input. Only the output is connected. The image node it samples is named in **Source**, not connected.

## Source

**Source** is the image node to sample, such as `Grade1`, or `Group1.Grade1` for a node inside a group. It cannot have an expression. With Source empty, the node makes no curves.

The node is looked for in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins. Starting the text with `app.` looks in the project only. Renaming the node, or a group around it, changes the text in Source to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. Deleting the node leaves the text as it was, and the node shows an error until a node of that name exists again.

**Layer** is the layer of the source to sample. The default is rgba. The menu lists the layers the source has. A layer the source no longer has stays chosen, and the node shows an error naming it.

## Sampling

**Mode** chooses what is sampled:

- Pixel: the single pixel under **Pixel**.
- Region (the default): every pixel of the rectangle **Bottom Left** and **Size** cover, reduced with **Statistic**.

**Pixel** is the position sampled in Pixel mode, in canonical coordinates. It is enabled only in Pixel mode. **Bottom Left** is the bottom left corner of the region and **Size** its width and height, in canonical coordinates; they are enabled only in Region mode. All three may be animated, and each sample frame uses their value at that frame. When Source is first set and they still hold their defaults, the region becomes the source's format and the pixel its centre.

While the settings panel is open, the viewer shows a handle for the pixel in Pixel mode and a rectangle for the region in Region mode. Dragging them changes the controls.

**Statistic** is what a region reduces to, for each channel: Mean (the default), Minimum or Maximum of its pixels. It is disabled in Pixel mode, where a pixel is its own mean, minimum and maximum.

Pixels outside the image read 0. A region that covers no pixel at all is an error.

**Luminance** makes one curve of the luminance of the layer's colour channels instead of one curve per channel. It is off by default. **Luminance Math** chooses the weights: Rec. 709 (the default), Rec. 2020, ACES AP0, ACES AP1, CCIR 601, Average or Max. It cannot be animated. A layer without red, green and blue channels uses its first three channels, or its only channel, as the colour.

The source is rendered at full resolution, in the first view, at each sample frame. The progress of a long cook shows in the Progress panel, where it can be cancelled. A cancelled cook stays cancelled until the cancelled node changes: an edit to it, or to anything it reads or samples, such as Source or a node upstream of Source. An edit to another node of the network does not clear it. It also clears once nothing uses the node's curves any more. Until then, a render of parameters its curves drive fails with an error naming the cancelled node, rather than using older values.

## Curve names

There is one curve per channel of the layer. For rgba they are `r`, `g`, `b` and `a`. For any other layer the name is the layer and the channel joined with an underscore, in lower case, such as `depth_z`. With **Luminance** on, the only curve is `lum`.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no image`, when Source names this node, a curve node, a Curve Network or another node without an image.
- `<Node> has no layer <layer>`
- `The window sampled from <Node> holds no pixel`
- `<Node> has a pixel that is not a finite number at frame <frame>`
- `<Node> could not be rendered at frame <frame>`, followed by the reason when there is one.

## Circular references

A source that depends on the curves of this node is refused with a persistent error on the node. The error clears when you change Source, or once the source no longer depends on this node's curves, such as when the parameter named stops being driven by this network or an export stops targeting it. The messages are:

- "Sampling <Node> forms a cycle: it depends on this node".
- "<Node.knob.x> is driven by this network, which samples <Node>". Outside a network, it reads "this node" instead of "this network".
- "<Node.knob.x> reads this network through curveNet(), and this network samples <Node>".

A refused source makes no dependency. A source whose parameters are driven by another network depends on that network, which cooks first.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

Every sample renders the source once, so a long range or a high sample rate on a slow source takes a while to cook.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it. **Export Prefix** is a node path found as Source is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
