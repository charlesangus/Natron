# USDRead

Reads a USD file (`.usd`, `.usda`, `.usdc`, `.usdz`), a MaterialX file (`.mtlx`, its materials under `/MaterialX`; see [MaterialX](MaterialX.md)) or an Alembic file
(`.abc`, through USD's Alembic file-format plug-in) as a scene. Its layer sublayers the
file, so prims keep their paths, and carries the file's up axis, meters per unit,
default prim and time codes per second. Nothing is converted unless a Match
toggle below is on.

Time maps by seconds: project frame `f` reads the file at timecode
`(f + Frame Offset) x timeCodesPerSecond / project fps`, identical to `f + Frame
Offset` when the rates match.

The file is opened once as USD's shared layer for it, which every reader of the
file and every stage composing it use. A file changed on disk is read again only
by Reload: it reloads, in place, the file and every file it sublayers, references
or loads as a payload whose modification time moved, so every stage using them,
the viewer's included, shows the new content. A reload waits for the scene
evaluations under way to finish and stops the viewers' renders first
(SceneWriteBarrier). The node is keyed on the stamps of all those files as of its
last Reload, so a changed nested file re-authors its layer, and the other nodes
reading the same file are re-keyed with it.

A file that is missing or does not parse sets a
node error carrying USD's diagnostic, and the scene action fails.

## Sequence

**Sequence** reads File as a numbered sequence, `cache.####.usd` or
`sim.%04d.abc`, played as one animated scene: a cache written as one file per
frame, or in chunks of several frames. Turning it on, or changing File while it
is on, sets **Start Frame** and **End Frame** to the files on disk; Reload
follows them while they still match, so files added since are read.
File's browser lists a numbered sequence as one entry while Sequence is on, and
single files while it is off.

The scene graph comes from one file, the **Template File** (empty: the first
file used, at Start Frame), which this node's layer sublayers as it does a single
file. Each frame's time samples come from the file of that frame, through USD
value clips authored on the **Clip Prim Path** (empty: the template's default
prim, else its first root prim) in the clip set **Clip Set**. USD opens a clip
file when a value is first read from it, so a long sequence plays without
opening all of it, and the files stay USD's shared layers, reloaded by Reload
like any other. Clips supply time samples only: a value a file authors only as
a default is not read, so an attribute keeps the template's value there, and a
file with no time samples at all draws a node warning naming it.

Frame `f` shows the file numbered `f + Frame Offset`, at the time mapping above.

- **Clip Source Prim** is the prim of each file whose samples the clip prim
  reads; empty is the Clip Prim Path.
- **Frame Step** uses every n-th file, each held until the next one used.
  Between files that follow on, a time between two frames blends the two
  files' values; a file held over a step or a gap does not blend into the next.
- **Frames Per File** reads files numbered that many frames apart, each for that
  many frames.
- **Missing Frames**: a file missing from the numbering between Start Frame and
  End Frame is an error naming its number (**Error**), or the file before it is
  held over the gap (**Hold Previous**).
- **Time In File**: **Automatic** starts each file's time at its first time
  sample, wherever it sits (the first and last files are opened to find out,
  every file when those two disagree); **Frame Number** takes a file's time at
  its number to be its number, and opens no file for it.
- Alembic files list a time sample at 0 whatever frames they hold, so their
  first sample does not say where a chunk starts: Automatic reads an Alembic
  sequence as Frame Number does, with a node warning when its files hold more
  than one sample. Write each chunk's samples at the frames it covers, and set
  Time In File to Frame Number to clear the warning. A file of one sample reads
  it whatever the frame, with no warning.
- **Manifest**, the list of attributes the clips may animate, which USD reads
  instead of opening every file: generated from the first file (default), from
  every file (for sequences whose files differ; opens them all), or read from
  **Manifest File**. A generated manifest stays in memory; USDWrite writes it
  beside the file it writes, as one more `name_layerN` file. The files opened,
  for the manifest or for Time In File, are the ones checked for time samples
  and time codes per second: with Frame Number and a Manifest File, none is.
- **Loop** plays the repeats up to **Loop Until Frame**; later frames hold the
  frame shown at it. **Loop Ends Match** leaves out of each repeat but the final
  one what repeats the first frame: the last file's last frame, and the frames
  Frame Step holds it over. For sequences whose last frame equals their first.

Files whose time codes per second differ from the template's draw a node
warning; a frame advances a file's time by the same seconds as the scene's, at
the template's rate. One file matching the pattern is read as a
one-file sequence, with a warning.

## Up axis and units

The project's Up Axis and Meters Per Unit are what every Natron-authored layer
uses. A file whose metrics differ is read as it is, with a node warning naming
each aspect that differs and the toggle that converts it; a metric the file does
not author is named as USD's fallback (`Y`, `0.01`).

- **Match Project Up Axis** rotates a Z-up file -90 degrees about X in a Y-up
  project, and a Y-up file +90 degrees in a Z-up project.
- **Match Project Units** scales the file uniformly by its meters per unit / the
  project's. Camera clipping ranges, focus distances, focal lengths and apertures
  (time samples included) are rescaled too, since the transform does not reach
  them; other lengths (light sizes, shader parameters) are not.

Both default off and correct independently. The correction is a `rotateX` and/or
`scale` op prepended to the transform of each topmost transformable prim (after
`!resetXformStack!` where there is one, and on any descendant that resets the
stack), authored in this node's layer: the file is not edited and no prim moves
in the hierarchy, so downstream prim patterns still match. A prim that already
has an op of the same name, such as a file exported from a corrected read, gets
the next `_<n>` name. Once an aspect is converted the layer carries the project's
value for it, so the scene reports the project's metrics from this node on.

**Use File Metrics For Project** sets the project's Up Axis and Meters Per Unit
to the file's (fallbacks where unauthored), as one undoable edit. It is a one-shot
copy, and is disabled while no file is set.

## Initial Draw

**Initial Draw** sets how viewers draw the file's top-level prims: the prims that
the file, or a file it sublayers, defines at its root. A root prim the file only
overs is left alone, and so are prims other nodes add to the scene, such as a
primitive merged with the read, which keep their own draw.

- **BBox** (default) draws each top-level prim as one box, from its extents hint,
  or as a marker where it has none. A large file shows its layout at once, and no
  payload is loaded.
- **Levels** opens the hierarchy **Levels** deep below each top-level prim and
  boxes the prims there; 1 boxes the top-level prims' children.
- **To Kind** opens the hierarchy below each top-level prim down to the first
  prim whose kind is **To Kind** or derives from it (an Assembly is a Group;
  Groups and Components are Models), and boxes that prim.
- **Geometry** draws the top-level prims' geometry, as far as their payloads
  are loaded.
- **Geometry (Load Payloads)** draws their geometry and has each viewer load every payload
  below them.

Both walks stop at an unloaded payload, which is boxed where it is. These are
draw rules carried beside the scene, not edits to it: the node's layer is the
same whatever Initial Draw says, renders and written files never see them, and a
change re-draws the viewers without composing anything again. A draw state set in
a viewer, or set by a node further down the graph, takes precedence. Rows the
rules decide name this node as their origin.

Tolerance: none recorded.
