# USDGraft

Grafts chosen prims of the Source scene, each with everything under it, into the Main scene. Each
row names a prim of Source (Source Path) and where it goes (Destination Path, appended to Prim
Path). Everything is authored in layers of the node's own over the composed inputs, so upstream
layers are never edited and the grafts follow later edits to Source.

## Inputs

- **Main** (input 0) is the scene the prims are grafted into. It passes through otherwise
  unchanged.
- **Source** (input 1, optional) is the scene the prims come from. With nothing connected the node
  passes Main through and grafts nothing.

A graft is a prim defined at its destination that internally references the Source prim, in a layer
that stacks Source's whole layer stack. It is not a flattened copy, so edits upstream of Source
still show. Source's own prims stay where they are in Source; Main gets copies by reference.

## Where a prim goes

Prim Path (`primPath`, default `/`) is the prim every row's Destination Path is appended to. A blank
Prim Path reads as `/`. Where Main has no prim at Prim Path, or at any ancestor of a graft, the node
creates it, using Parent Type (`parentType`: Xform, Scope or None, default Xform) and Parent
Specifier (`parentSpecifier`: Define or Over, default Define). A prim Main already has is left
alone. Kind (`kind`, default None) is the model kind the Prim Path prim is created with, and only
when Main has no such prim; None authors no kind. Over authors the missing ancestors as overrides
only, so unless a stronger or later layer defines them, they and the grafts under them are not drawn
or rendered.

Destination As Parent (`destinationAsParent`, default on) decides how a row's Destination Path
is used. With Prim Path `/World`, Source Path `/geo/sphere` and Destination Path `new`:

- **On**: the prim keeps its name under the destination, giving `/World/new/sphere`.
- **Off**: the prim takes the destination as its own path, giving `/World/new`.

A blank Destination Path stands for Prim Path itself, so with Prim Path `/World`:

- On: `/geo/sphere` grafts to `/World/sphere`.
- Off: it grafts to `/World`, which is the Prim Path prim itself.

A leading `/` on Destination Path is the same as none. Destination Path must be a prim path under
Prim Path, such as `new/ball`.

## Rows

Source Count (`sourceCount`, default 1, 0 to 1024) is the number of rows, and each row is a group
Source n with these knobs, where n is the row number:

- **Enable** (`enable<n>`, default on). Off, the row grafts nothing, as if it were not there.
- **Source Path** (`sourcePath<n>`). The prim of Source to graft, with everything under it, such as
  `/geo/sphere`. It must be an absolute prim path other than `/`. Blank, the row grafts nothing.
- **Destination Path** (`destinationPath<n>`). Described above.
- **Keep Position** (`keepPosition<n>`, default off). See below.
- **Keep Material** (`keepMaterial<n>`, default off). See below.

Each row has two buttons. **Add After** (`addAfter<n>`) inserts a row with default values below the
row, and **Remove** (`remove<n>`) removes the row. The rows below move up or down with their
animation, expressions and links. The buttons do nothing while Source Count is animated, linked or
set by an expression. A blank or disabled row, or one with a blank Source Path, contributes
nothing and raises no message. Rows are taken in order.

## Make Unique and composing with Main

When a destination already holds a prim of Main, there are two outcomes, chosen by Make Unique
(`makeUnique`, default off).

**Off**: the graft and Main's prim compose into one prim. Main's local opinions are stronger than
the graft, because a reference is weaker than local opinions. So where both author a value, such as
a transform or a visibility, Main's value wins and Source's shows only where Main has no opinion.
Two rows that graft to the same path compose in the same way.

**On**: the graft takes the first free suffix `_1`, `_2`, ... on its name, free of Main's prims and
of the grafts of the rows before it. With Prim Path `/World` and Destination Path `new`, where Main
already has `/World/new/sphere`:

- Make Unique off: `/World/new/sphere` is Main's sphere composed with Source's.
- Make Unique on: the graft is `/World/new/sphere_1`, and Main's sphere is untouched. A second
  row grafting another `sphere` to the same place gets `/World/new/sphere_2`.

The suffixes depend on Main's prims, so they are learned when the node first evaluates. Before
that, a path the viewer or an upstream lookup maps through the node is taken as unsuffixed.

## Frame offset

One time offset applies to the samples of every row's grafted prims. It is authored on the graft
reference and converted through the time codes per second of Main and the project frame rate.
Frame Offset Mode (`frameOffsetMode`, default Offset) chooses it:

- **Match Start Times** moves Source's start time onto Main's. Source's is its start time code, or
  else the earliest time sample on the grafted prims. Main's is its start time code, or else the
  project's first frame. Where Source has neither a start time code nor samples, nothing moves.
- **Offset** moves the samples by Frame Offset (`frameOffset`, in frames at the project frame
  rate, default 0).
- **Match And Offset** matches the start times, then moves the samples by Frame Offset.

Frame Offset is ignored by Match Start Times. For example, Source animates a ball from frame 1001 to
1100 and the project starts at frame 1. Match Start Times shows frame 1001 of Source at frame 1.
Offset with Frame Offset 10 shows what Source has at frame f at frame f + 10. Match And Offset with
Frame Offset 10 shows frame 1001 of Source at frame 11.

## Keep Position

With Keep Position on, a row's grafted prim stays where it is in Source's world space, not where its
new parent puts it. The node authors a transform op, `xformOp:transform:graftKeep`, first in the
grafted prim's op order and in a layer above the graft. It cancels the difference between the
world transforms of the two parents: the inverse of the destination parent's world transform times
the Source parent's. The destination parent is taken as the grafted scene has it, so a row grafted
under another row's graft follows that graft and its own kept position. Where a graft composes with
a prim of Main (Make Unique off), the op joins the composed op order, which is Main's when Main
authors one, so Main's transform is kept and the prim moves with it to the Source parent's place.
It is sampled at every frame of the project range when either parent's
transform might change in time, and authored as a single value otherwise. With Keep Position off,
the prim takes its new parent's transform. A grafted prim that is not transformable gets a node
warning and no op.

## Keep Material

With Keep Material on, a material the grafted prim gets from a binding on one of its Source
ancestors, outside the graft, stays bound: the grafted prim gets a binding of its own to that
material. Off, the prim takes the bindings of its new ancestors. The bound material follows the
link rules below. A material that lies outside the Materials Scope and outside every grafted prim
is not bound, and the node warns.

## Links

A relationship target or attribute connection of a grafted prim that points outside the graft
follows these rules.

- A link to a prim that another row of the same Source grafts follows that graft, so it points at
  the grafted copy.
- A link into the project's Materials Scope (Project Settings, default `/materials`) passes
  through: the material is carried to Main's Materials Scope at the same path, and the link keeps
  pointing at it. This includes the bindings Keep Material makes.
- Any other link is dropped from the grafted property and named in a node warning.

## Errors and warnings

Errors fail the scene action.

- `Prim Path "<value>" is not / or an absolute prim path such as /World/Group.`
- `Source <n>: Source Path "<value>" is not an absolute prim path such as /geo/sphere.`
- `Source <n>: Destination Path "<value>" is not a prim path under Prim Path, such as new/ball.`
- `Source <n> would graft <path> at /: give it a Destination Path, a Prim Path, or turn on
  Destination As Parent.`
- `USD could not compose the Source scene.`, `USD could not compose the Main scene.` and `USD
  could not compose the grafted scene.`
- `Could not graft the Source prims.`
- `USD could not author the parent <path>.`, `USD could not author the position of <path>.` and
  `USD could not author the material of <path>.`, for failures writing the node's layers.

Warnings leave the rest of the scene intact and clear when the cause does.

- `Source <n>: the Source scene has no prim at <path>, so the row grafts nothing.`
- `Source <n>: <path> could not be grafted, so the row grafts nothing.`
- `Source <n>: <path> is not transformable, so its position is not kept.`
- `Source <n>: the material <path> bound to <path> lies outside the Materials Scope and every
  grafted prim, so it is not kept.`
- `<property path> points to <target>, which no row grafts, so the link is dropped.`

A Source Path that no prim of Source defines is a warning, not an error.

Tolerance: none recorded.
