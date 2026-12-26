# USDEditTransform

Transforms the prims of its scene input that Prim Pattern names. The pattern is a
list of absolute prim paths separated by spaces, whose names may use `*` (any run
of characters) and `?` (any one character): `/World/Geo/*` names every child of
`/World/Geo`. Only active, defined prims that can hold a transform match. The
node does not touch colour.

The transform is translate, rotate in the chosen order (degrees) and scale (scale
x Uniform Scale) about Pivot, authored on every match as one matrix op named
`xformOp:transform:` and the node's name (with a numeric suffix if the prim
already has an attribute of that name). A rename re-authors the op under the new
name.

Mode sets how the op combines with what the input authors:

- Append adds the op after the prim's existing ops, so it acts in the prim's
  local space, under its existing (possibly animated) transform. Pivot is in that
  local space. USD takes a prim's op order from its strongest opinion alone, so
  where the input merges branches that each appended a transform to the prim,
  the composed order holds only the stronger branch's ops; Append goes after
  the ops of every branch instead, keeping them all.
- Replace authors `!resetXformStack!` and the op alone: the prim's own ops and its
  parent's transform are discarded, and the transform places the prim in world
  space.

Centre Pivot sets Pivot to the centre of the matched prims' untransformed bounds
at the current frame, as one undoable edit.

Knobs that are not animated author default values; an animated knob authors a
time sample at every frame of the project range, as in USDCamera.

A pattern that matches nothing passes the input scene through unchanged and sets
a warning on the node. A pattern entry that is not an absolute path sets a node
error and the scene action fails.

## Per-prim transforms

One node can move each prim it matches by a different amount. The hidden Prim
Transforms parameter holds a table keyed by prim path, one entry per prim. An
entry is either relative or replacing:

- A relative entry's matrix is applied after the op Translate, Rotate, Scale and
  Pivot make, so the prim keeps the shared values' motion and the entry adds its
  own offset. Changing the shared values moves the prim too.
- A replacing entry's matrix is the prim's op in place of the shared one, so the
  shared values no longer move it.

Either way the matrix acts in the op's space: the prim's local space after its
existing ops in Append mode, world space in Replace mode. Prims without an entry
use the shared values exactly as before, and entries for prims the pattern does
not match are ignored. Entries are keyed by path, so a renamed prim loses its
entry.

The 3D viewer writes the table when one edit moves several prims by different
amounts that one set of shared values cannot express (dropping a selection onto
a surface, aligning, distributing): every dragged prim gets an entry, each moved
exactly by its own amount, in one undoable edit. A prim the node already moves
gets a relative entry when the shared values are animated, so it keeps their
motion, and a replacing entry holding the shared values' matrix when they are
not; a prim the node did not move yet gets a replacing entry that leaves it where
it was. A drag of one amount changes the shared values as before, unless the
table holds a relative entry, whose prim would move with them: then the dragged
prims get entries instead. A drag of a prim with an entry changes its entry.

An entry is either one matrix or keys at frames. A single matrix changes as a
whole when it is dragged, so the prim moves by the same amount at every frame; a
replacing single matrix is authored as a default value. Keys are authored as a
time sample at every frame of the project range, as is a relative entry over
animated shared values; a drag of a keyed entry keys the drag's frame. Between
keys the rotation is interpolated along the shortest turn and the rest of the
matrix linearly; before the first key and after the last the nearest key holds.
The viewer's Key Transform keys an entry where it is.

Each row of the saved text is the prim path, `+` for a relative entry or `=` for
a replacing one, `-` for a single matrix or the key's frame, and the first three
columns of the matrix's four rows, as twelve numbers; rows are separated by `;`.

## Viewport handles

While the node's settings panel is open, the 3D viewer draws handles on the first
match: an arrow per axis to move, a ring per axis to rotate and a box per axis to
scale (X red, Y green, Z blue; the handle under the pointer is yellow). The
arrows and boxes follow the axes of the space the op applies in; the rings are
about the same axes. Dragging a handle writes Translate, Rotate or Scale, and
each drag is one undoable edit.

Tolerance: none recorded.
