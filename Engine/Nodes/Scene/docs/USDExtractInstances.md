# USDExtractInstances

Turns instances of its scene input into prims of their own, which later nodes can
edit one by one. Each extracted prim is a reference to what its instance draws,
placed where the instance is. The instance it replaces is hidden or deactivated, so
only the copy is drawn. The node authors everything in its own layer; nothing the
input authors is deleted.

Type says what the instances are:

- Point Instancer (the default): instances of a point instancer, picked by index.
- Native Instances: prims that USD draws as instances of a shared prototype, picked
  by path.

## Instances

For point instances, write the path of the instancer and then the indices of its
instances in square brackets. Entries are separated by spaces.

- `/World/inst[3]` is one instance. `/World/inst[0 2 5-7]` is several. A range such
  as `5-7` includes both ends. `/World/inst[*]` is every instance.
- A path with no brackets, or a pattern such as `/World/inst*` that matches point
  instancers, gives every instance of each match.
- The first instance is 0. An index is the position of the instance in the
  instancer's `protoIndices`, at the first frame of the project's frame range. The
  node turns it into the instance's id there, the element of `ids` at that position,
  or the index itself when the instancer has no `ids`. It then follows that id at
  every frame, so an instance stays the same one when others come and go.
- `[*]` also takes the instances that appear at later frames of the project's frame
  range.
- Brackets name instances only directly after a literal absolute path, and only when
  they hold digits, `-`, `*` and spaces. `/World/Box[0-3]` is therefore an instance
  entry, and an error unless Box is a point instancer. Brackets after a name with a
  wildcard, or holding anything else, keep their meaning in a path expression.
  Commas, an empty `[]`, a second `[...]` after the first, and an entry joined to a
  set operator are errors.
- Instances that share an id are removed together, so all of them are extracted.
  The node warns about it.
- Nested selections such as `/path[2][7]` are not supported. Extract the outer
  instance first. The instancer inside it is then a real prim, which a second
  USDExtractInstances or a USDPrune reaches by its path.

For native instances, write the paths of the instanceable prims, or a pattern such
as `/World/tree*`. A match that is not an instance is skipped with a warning.
A path of a prim inside an instance is an error that names the instance to extract.
When that instance is extracted too, the prim is left as it is in the copy, with a
warning.

An empty Instances passes the scene through without a warning. When nothing is
extracted, the scene also passes through unchanged and the node warns. An instance
that is hidden or inactive in the input is not extracted, and so is an instance of a
hidden instancer. The node warns about them. An index the instancer does not have
is skipped with a warning that names it.

## Where the prims go

- Prim Path (`/extracted` by default) is the prim they go under. The node
  creates it, and the prims above it, when the scene does not have them. When it
  exists, the extracted prims go under it and keep their world position, however it
  is transformed.
- Point instances are created at `<Prim Path>/<instancer name>/instance_<index>`.
  The prim named after the instancer is a plain transform.
- Prim Name replaces `instance`. With `hero`, the prims are called `hero_3`,
  `hero_5` and so on. It takes the characters of a prim name, and no digit first.
  Empty means `instance`.
- Instances born at a later frame take the next numbers after the instances of the
  first frame, because the indices of instances that died are used again. The prim
  is invisible at the frames where its instance does not exist.
- Flatten Hierarchy puts the prims right under Prim Path, without a prim for
  each instancer. When two instancers give the same name, that is an error. Extract
  them with separate nodes that differ in Prim Path or Prim Name.
- Native instances always go right under Prim Path, named like their source.
  With Prim Name, they are called `<name>_0`, `<name>_1` and so on, in the order
  of their paths. Flatten Hierarchy is off for them.
- Each prim is placed with one transform matrix, the instance's world transform made
  relative to the new parent. The prim has the type of its prototype. When the
  prototype has no type that takes a transform, the prim is a transform.
- When the parent's transform cannot be inverted, the matrix goes to the world with
  `!resetXformStack!`.

A path that already exists in the input is an error. So is a Prim Path inside
the instancer, inside a native instance, under an inactive prim, or at or inside a
prototype of the extracted instancer.

## Prototypes

- From Instances (the default) copies what each instance draws: its prototype for a
  point instance, the instance itself for a native one. The copy is an internal
  reference, so editing the prototype downstream also changes the copies. Turning
  geometry off inside a prototype removes it from the copies.
- From Existing Primitives copies the prim at Prototype Prim instead, for every
  instance. Use it to swap in a more detailed model. The prim keeps its own geometry
  and takes the position of the instance. Its own transform is replaced.
- Prototype Prim has to be a loaded, active prim. Anything else is an error.
  An invisible one, or one under an invisible parent, gives invisible copies, and
  the node warns.
- Modify Source sets what happens to the prim at Prototype Prim. Hide
  Source Primitive makes it invisible and leaves the copies visible. Hiding it also
  hides instances left in the scene that draw it, and an already invisible prim
  gives invisible copies. A prim inside an instance cannot be hidden, which is an
  error. Do Not Modify leaves it alone.
- Prims without a type cannot be hidden. For those, use Source Mode Deactivate. A
  Prototype Prim without a type is not hidden, and the node warns.
- An instancer cannot be extracted when it is itself drawn as a prototype of another
  instancer: extract that one first.
- Make Instanceable makes the extracted prims native instances. Prims that share a
  prototype then draw faster, and nothing below them can be edited.
- Deactivate Extracted Instancers deactivates a point instancer when every one of its
  instances is extracted. It stays active when only some are. It also stays active,
  with a warning, when something inside it is still used outside, such as a material.

## Source Mode

Source Mode says how the instances that were extracted are removed.

- Hide (the default) adds their ids to the instancer's `invisibleIds`, keeping what
  the input hides at each frame. For native instances, it sets `visibility` to
  invisible.
- Deactivate adds their ids to the instancer's `inactiveIds`. For native instances,
  it sets `active` to false. The ids are off at every frame and later nodes cannot
  show them again.

The copies do not follow the removal of their source.

## Animation and freezing

- With Freeze Extraction off (the default), the extracted prims follow the input.
  When positions, orientations, scales, prototypes, ids, velocities or a transform
  above the instancer move, the node authors a transform at each frame of the
  project's frame range. It also authors visibility for instances that come and go.
  Source Mode Hide adds the removal at each frame the input varies.
- With Freeze Extraction on, the node extracts once, as the scene is at Frame, and
  authors no time samples. The prims stay still. Frame is read at the project's
  first frame, so an animated Frame is not followed.
- Freezing does not stop animation inside a prototype below its root, since the copy
  references it.
- An instance that switches prototype keeps the first one it has, and the node
  warns. This does not apply to From Existing Primitives.
- Sub-frame motion from `velocities`, `accelerations` and `angularVelocities` is
  not followed. The prims have a transform at every whole frame and USD blends
  between them.

## Primvars and materials

- Primvars of the instancer with one value for each instance (vertex or varying)
  become constant primvars on each extracted prim, holding the value of its
  instance. Constant primvars of the instancer, and those it inherits, are copied as
  they are. A primvar that the prototype sets itself stays when the instancer only
  inherits it. One without a value for each instance is not carried, and the node
  warns.
- Scalar Primvars turns a per-instance primvar with no element size into a single
  value instead of an array of one. Primvars that USD defines as arrays, such as
  `displayColor` and `displayOpacity`, stay arrays.
- The prims get the purpose of their instancer, unless the prototype sets its own.
- Bind Materials binds the material that applies to the source to each extracted
  prim: the one bound on or above the instancer, or above the native instance. Turn
  it on when the material is not inside what is copied. A material inside the
  prototype follows by itself. A binding the prototype makes itself stays, unless the
  source's is stronger than its descendants. With From Existing Primitives and native
  instances, a material inside the source is not bound, and the node warns.

## Limits

Point instances:

- Bindings, purpose or primvars set on a prim between the instancer and its
  prototypes are not carried. Nor are the draw mode it passes down, and the
  collections it belongs to, light linking included.
- Freezing does not stop animation inside a prototype below its root.
- An animated Frame is read at the project's first frame.
- An instance that switches prototype keeps its first one.

Existing primitive:

- Hiding it also hides instances left in the scene that draw it. An already
  invisible one gives invisible copies.

Prims without a type:

- They cannot be hidden. Use Deactivate.

Native instances:

- An instance nested inside an extracted instance stays as it is in the copy. It
  needs a second node, which extracts it from the copy. An instance inside one that
  is not extracted is an error, since USD does not take edits inside an instance.
- An instance under a point instancer, or drawn by one, is skipped with a warning.
- Collection bindings and light links that name the source path do not reach the
  copy.
- Edits below an instance that USD ignored take effect on the copy.
- A copy of a prim with a payload needs its own payload loaded.
- Make Instanceable does not make drawing faster, unless Prototype Prim is
  used. Every copy references its own source, so none shares a prototype.

## Payloads

In a viewer that leaves payloads unloaded, the node only sees loaded prims. An
instancer or native instance inside an unloaded payload is not found, and the node
warns that no loaded prim is there. A Prototype Prim in an unloaded payload is
an error. Loading or unloading anything re-evaluates the node. Renders load
everything, so what they extract is exact.

## Errors and warnings

Errors set a node error and the scene action fails:

- An entry that is not a point instancer, or is inside a native instance.
- A path that is not absolute, or an entry that does not parse.
- An instancer whose `ids` do not match its instances, or that has no usable
  transforms.
- A Prim Path that cannot take the prims, a path clash, or a prim at the
  destination that already exists.
- A Prototype Prim that is empty, missing, inactive, unloaded, inside an
  instance while it is to be hidden, or has Prim Path at or inside it.
- A Prim Name that is not a prim name.

Everything else is a warning, and the scene is still extracted: an index that does
not exist, a path with no loaded prim, instances skipped because they are hidden,
inactive or have no usable prototype, a primvar not carried, and an instance that
switches prototype.

Tolerance: none recorded.
