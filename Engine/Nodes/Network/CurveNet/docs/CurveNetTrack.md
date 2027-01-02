# CurveNetTrack

Tolerance: none recorded.

Track turns the tracks of a Tracker node into curves. Name the Tracker, and the curves follow its tracks over time: their positions, their errors and the corners of their patterns. Use it to drive parameters from a track, or to clean a track up with curve nodes and export it back onto a track.

It has no input. Only the output is connected. The Tracker it reads is named in **Source**, not connected. The tracks are read from their parameters, never tracked again.

## Source

**Source** is the Tracker node to read, such as `Tracker1`, or `Group1.Tracker1` for a node inside a group. It cannot have an expression. With Source empty, the node makes no curves.

The node is looked for in the group that holds this node first, then in each group around it up to the project. The nearest group that holds a node of that name wins. Starting the text with `app.` looks in the project only. Renaming the node, or a group around it, changes the text in Source to match. Pasting or duplicating this node together with that node makes the copy name the pasted node. Deleting the node leaves the text as it was, and the node shows an error until a node of that name exists again.

**Tracks** picks the tracks to read by script name: names separated by spaces, where `*` matches any run of characters and `?` any one character. The default `*` reads every track. A track disabled over the whole range makes no curves.

## What is read

**Position** (on by default) makes the position of each track: its center plus its offset, where the viewer draws it. **Error** (off by default) makes the error of each track at each frame it was tracked. **Pattern** (off by default) makes the four corners of each track's pattern, where the viewer draws them.

Positions are canonical project-format coordinates.

## Curve names

Each track's curves start with its script name:

- `<track>_x` and `<track>_y` for its position.
- `<track>_error` for its error.
- `<track>_patternTopLeft_x` and `_y`, then `patternTopRight`, `patternBtmRight` and `patternBtmLeft` for the corners of its pattern.

An Export onto a track's center, such as `Tracker1.track2.centerPoint`, pairs By Name the curves `centerPoint_x` and `centerPoint_y`. Export a track's position with Match set to In Order, or after a Rename, to drive another track; with no offset on that track, its position then equals the first track's at every frame. The Tracker refuses to track a driven track.

## Errors

- `The parameter Source (source) cannot have an expression`
- `There is no node named <text>`
- `<Node> has no tracks`, when Source names a node that is not a Tracker.
- `There is no track named <track> in <Node>`, when a track is deleted while the curves cook.

## Circular references

A source whose tracks depend on the curves of this node is refused with a persistent error on the node, such as a track this network's export drives. The error clears when you change Source, or once the tracks no longer depend on this node's curves. The messages are:

- "Reading the tracks of <Node> forms a cycle: they depend on this node".
- "<Node.knob.x> is driven by this network, which reads the tracks of <Node>". Outside a network, it reads "this node" instead of "this network".
- "<Node.knob.x> reads this network through curveNet(), and this network reads the tracks of <Node>".

A source whose tracks are driven by another network depends on that network, which cooks first.

## Curve controls

**Curve Range** chooses the frames covered: Project Range, Custom with **Start** and **End** in frames, or Unbounded (the default), whatever frames the nodes below and the views ask for. **Override Sample Rate** turns on **Sample Rate**, in samples per second; off, it is one sample per frame. **Interpolation** is Hold, Linear (the default) or Cubic. **Extend Left** and **Extend Right** choose what happens outside the range: Hold (the default), Default Value, Cycle, Mirror or Slope. **Default Value** is used outside the range by Default Value; it is 0 unless you change it.

## Export

**Export** and **Export Prefix** are on the Curve page. With **Export** on, the curves this node outputs drive parameters of the node **Export Prefix** names: each curve drives the dimension it is named for, the way a Fetch Knob path names it. **Export Prefix** is a node path found as Source is: beside this node first, then in each group around it, or in the project only when it starts with app. Renaming that node or a group around it updates the path, unless **Export Prefix** is linked or has an expression; while it names no node it is left as written. Pasting or duplicating this node together with that node makes the copy name the pasted node; a clone keeps naming the original. A curve whose name matches no parameter of that node is listed in a warning on this node. A driven parameter cannot be edited while it is driven; turn **Export** off and its own value comes back. Neither knob makes the node cook again. For conflicts, cycles and deleting, see the Export node.

**Export Mode** is on the Curve page beside **Export**. At Replace, the default, each driven parameter takes its curve's value; at Add, the curve's value is added to the parameter's own value, so its own keys and edits show through.
