# USDReference

Brings a prim of another scene into the input scene at **Prim Path**, by a USD
reference or payload arc authored on that prim: the prim and its descendants
compose from the source under the path. The prim is defined when the input scene
lacks it, its missing ancestors as Xforms; otherwise the arc is added to the
prim's own.

- **Mode**: **Reference** always composes the source prim; **Payload** composes it
  while the payload is loaded, which Natron's scenes are by default.
- **Source**: a USD or Alembic **File**, or the scene connected to the **Source**
  input, every layer of it (USDWrite writes that stack beside the file it
  writes).
- **Source Prim** is the prim of the source to bring in. Empty is the source's
  default prim; for the Source input, its first root prim when it has no default
  prim.
- **Instanceable** marks the prim instanceable, so prims referencing the same
  source share one copy of it in USD and in renders; its descendants can then
  not be edited one by one.

**Reload** reads the file again, with every file it sublayers, references or
loads as a payload, in place, so every scene using them shows their content on
disk.

## Sequence

With Source on File, **Sequence** reads File as a numbered sequence,
`cache.####.usd` or `sim.%04d.abc`, played as one animated prim: a cache written
as one file per frame, or in chunks of several frames. Turning it on, or changing
File while it is on, sets **Start Frame** and **End Frame** to the files on disk;
Reload follows them while they still match, so files added since are read.
File's browser lists a numbered sequence as one entry while Sequence is on, and
single files while it is off.

The arc targets the **Template File** (empty: the first file used, at Start
Frame), which gives the prim its hierarchy, types and default values. Each
frame's time samples come from the file of that frame, through USD value clips
authored on Prim Path in the clip set **Clip Set**. USD opens a clip file when a
value is first read from it, so a long sequence plays without opening all of it.
In Payload mode nothing is read from the clips while the payload is unloaded.
Clips supply time samples only: a value a file authors only as a default is not
read, and a file with no time samples at all draws a node warning naming it.

Frame `f` shows the file numbered `f + Frame Offset`.

- **Clip Source Prim** is the prim of each file whose samples Prim Path reads.
  Empty is Source Prim, else the template's default prim, else its first root
  prim.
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

Tolerance: none recorded.
