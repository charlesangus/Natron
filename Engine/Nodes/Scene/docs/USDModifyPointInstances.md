# USDModifyPointInstances

Changes the point instances of its scene input: moves, turns and scales them, sets
their per-instance attributes and primvars, hides or deletes them, and adds copies.
The node authors everything in its own layer; nothing the input authors is deleted.
Every per-instance array of an instancer stays in step with the others, so deleting
or copying instances keeps positions, orientations, scales, velocities, ids and
primvars matched.

## Choosing the instances

Write the path of a point instancer in Instances and then the indices of its
instances in angle brackets, entries separated by spaces:

- `/World/inst<3>` is one instance, `/World/inst<2 4>` two and `/World/inst<0 5-7>`
  several. A range includes both ends. `/World/inst<*>` is every instance.
- A path with no angle brackets, or a pattern that matches point instancers, gives
  every instance of each match.
- An index is the position of the instance at the first frame of the project's frame
  range. At other frames the instance is followed by its id when the instancer
  authors `ids`, so an instance keeps its changes while others are born or die.

Instancer takes point instancers whose every instance changes, as paths separated by
spaces or a pattern such as `/World/*`. A literal path of a prim that is not a point
instancer is an error; the other prims a pattern matches are skipped.

An instancer nested inside the prototypes of another instancer is left unchanged
with a warning. Skip Validation skips that check, which saves time with very many
instancers.

## Modify Using

Modify Using says where the changes come from. The transform (Transform Modify
Using) and each property (its Modify Using column) can each use it or pick their own:

- Recorded Edits: edits recorded on the node for picked instances.
- External Geometry: the points of the External Geometry input. Point numbers match
  instance indices, or with Match By ID the `id` point attribute matches instance
  ids. Group and Transform Group keep only the points of one point group. Points
  that match no instance are counted in a warning.
- Uniform Values: the node's own values, the same for every selected instance.
- Snippet: a wrangle snippet run once per selected instance.

## Transform

Enable Transform turns the transform change on. With Uniform Values, the selected
instances are scaled, sheared, turned and moved about the pivot (Pivot Translate,
then Pivot Rotate) in Transform Order and Rotate Order, after their own transform.
Velocities and accelerations change with the transform, and angular velocities turn
with its rotation.

- Move Centroid To Origin puts the pivot at the centroid of the selected instances
  and sets Translate to bring it to the origin.
- Move Pivot To Centroid puts the pivot at the centroid.
- Match Pivot To Instance puts the pivot at the first selected instance, turned as
  it is.

With External Geometry, each matched instance takes its point's `P`, its `orient`
(or a frame from `N` and `up`), its `scale` times `pscale`, and `v`, `w` and `accel`
as velocities, angular velocities and accelerations.

## Recorded Edits and Edit mode

Recorded edits are moves, copies and prunes made on picked instances in the 3D
viewer. They are saved with the project and need no Instances or Instancer: an
instancer with recorded edits is edited whether or not it is selected.

Open the node's settings, turn the viewer's selection level to Instances and pick
instances. With the transform modified using Recorded Edits, the transform handle
stands at the centre of the picked instances:

- Dragging it moves, turns or scales them about that centre, as one undo step. The
  viewer shows the node's output as the drag goes.
- Holding Shift as the drag starts records a copy of each picked instance, moved by
  the drag, and turns Add Duplicates on; the instances themselves stay.
- Delete or Backspace prunes the picked instances, as one undo step: deletes them
  when Prune Method is Delete, else hides them, and sets Prune Method to Recorded
  Edits. Later prunes keep deleting or hiding as Prune Method did before it became
  Recorded Edits. Pruning a recorded copy removes it.

Each edit is kept by instance: by its id when the instancer authors `ids`, so it
follows the instance when the input reorders its instances, else by its index. A
move is applied after the instance's own transform at every frame, so it rides on
an animated instancer. Edits that name instances the input does not have are kept
and counted in a warning.

## Snippet

Each selected instance is a point carrying `@P`, `@orient`, `@scale`, `@protoIndex`,
`@id`, `@v`, `@w`, `@accel` and its numeric primvars by name (`@Cd` for
`primvars:Cd`), all of which it can read. Only some of what it writes is written
back:

- with the transform modified using Snippet, `@P`, `@orient` and `@scale`, and
  `@protoIndex`, `@v`, `@w` and `@accel` when the instancer has those arrays;
- the attribute of each Properties row whose Modify Using is Snippet.

Any other write, `@id` among them, is ignored and named in a warning. The snippet
must neither add nor remove points. For example, `@P.y += @id * 0.1;` raises each instance by a tenth
of its id. `@Frame` and `@Time` make the result change over time.

## Properties

Each row of Properties sets one per-instance attribute. Name is the attribute; a bare
name such as `Cd` is the primvar `primvars:Cd`. The menu of the Name cell lists the
per-instance attributes of the instancers Instances and Instancer select (every array
whose length is the instance count), and picking one sets Type to its type. Type is
used when the instancer does not have the attribute yet, which is then added with
vertex interpolation. It can be any type a per-instance array holds: bool, the
integer types (uchar, int, uint, int64, uint64 and int2 to int4), half, float and
double scalars and vectors, points, vectors, normals, colours and texture
coordinates in half, float or double, quaternions, matrix2d, matrix3d, matrix4d and
frame4d, and string, token and asset. A matrix takes its numbers row by row.

- Uniform Values: Value is the value, numbers separated by spaces; a single number
  fills every component. With Use Snippet, the row's own Snippet runs once per
  selected instance and sets the attribute to what it writes to `@value`
  (`v@value` for three components); Value is then unused.
- External Geometry: the point attribute of the same name (`Cd` for `primvars:Cd`,
  `v` for velocities), with the same number of components.
- Snippet: the value the Snippet leaves in the attribute.

Get Properties adds a row for each per-instance attribute of the first selected
instancer; Get Properties From Geometry adds one for each point attribute of the
External Geometry input whose type a Type can hold. Both, like the pivot buttons,
read their input in the background and change the node when the read ends.

## Pruning

Prune Method says what else happens to the selected instances:

- Do Nothing keeps them.
- Hide adds them to `invisibleIds` while Prune is not 0, and shows them while it is 0.
- Delete removes them, from every per-instance array, while Prune is not 0.
- Recorded Edits hides or removes the instances the recorded edits prune.

## Duplicates

Add Duplicates adds a copy of an instance for each further External Geometry point
matched to it, placed at that point, and for each duplicate among the recorded edits.
Copies are added after deletion, are visible and get new ids above every id.

## Time

Per-instance arrays are written only at the frames where they can change: the
input's own time samples within the frame range, and every frame when the node's
values are animated, the External Geometry input varies or the snippet reads the
time. A sample equal to the one before it is dropped. Use Import Frame reads the
instancer at Import Frame only and holds the result at every frame.
