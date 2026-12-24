# USDAssignPrototypes

Switches instances of its scene input to another prototype. Point instances keep
their place and their transforms and draw a different prototype; native instances
reference something else. The node authors everything in its own layer; nothing
the input authors is deleted.

Type says what switches:

- Point Instancer - By Prototype (the default): every instance of the prototype at
  Prototype Index, in each point instancer Instancer Path names.
- Point Instancer - By Instance: the point instances Instances names.
- Native Instances: the instanceable prims Instances names.

## Choosing the instances

Instancer Path takes paths of point instancers separated by spaces, or a pattern such
as `/World/*`, which skips the prims it matches that are not point instancers. A
literal path of a prim that is not a point instancer is an error. Prototype Index is
the position, from 0, of a prototype in the instancer's `prototypes`; a position the
instancer does not have is an error.

For By Instance, write the path of the instancer in Instances and then the indices
of its instances in angle brackets, entries separated by spaces:

- `/World/inst<3>` is one instance, `/World/inst<2 4>` two and `/World/inst<0 5-7>`
  several. A range includes both ends. `/World/inst<*>` is every instance.
- A path with no angle brackets, or a pattern that matches point instancers, gives
  every instance of each match.
- An index is the position of the instance in `protoIndices` at the first frame of
  the project's frame range. The node follows the instance's id from there, so it
  stays the same instance at every frame when others come and go.

For Native Instances, write the paths of the instanceable prims, or a pattern such as
`/World/tree*`, which matches only instanceable prims. A path to a prim that is not
instanceable is skipped with a warning.

An empty selection passes the scene through without a warning.

## What they switch to

Replace With says what the instances switch to.

- Existing Prototype (the default): the prototype at New Prototype Index in the
  instancer's `prototypes`. For native instances, New Prototype Index counts the
  instanceable prims Instances selects, in the order written, and every one of them
  takes the references and payloads of that one. An index out of range is an error.
- Primitives: a new prototype that references a prim. Source says which:
  - First Input: the prim at Primitive Path in the Scene input. Primitive Path cannot
    hold an instancer it is assigned to.
  - Second Input: the Prototype Source input, as a whole. It must have a single root
    prim; several are an error. Put them under one root first.
  - Reference File: the prim at Primitive Path in Reference File, or the file's
    default prim when Primitive Path is empty. A file that does not resolve passes
    the scene through with a warning.

For point instances, the new prototype is a prim defined at
`<instancer>/Prototypes/<Prototype Name>`, referencing the source, and appended to
the end of the instancer's `prototypes`. `Prototypes` is defined as a Scope when the
instancer has no such child. Prototype Name is the name of the referenced prim when
it is empty; a name another prim already has gets `_1`, `_2` and so on after it.
When one of the instancer's prototypes already references the same prim with the same
offset, the instances switch to it and no new prototype is made. A prototype from the
Prototype Source input is always new.

For native instances, the new reference replaces the prim's references and payloads,
and the prim stays instanceable.

Frame Offset and Time Scale retime the new prototype: they become the layer offset of
its reference. A Frame Offset of 10 plays the prototype's animation 10 frames later,
and a Time Scale of 2 plays it at half speed. Time Scale must be above 0. The other
instances keep their timing.

Modify Source Primitive applies when Source is First Input. Hide Source Primitive
makes the prim at Primitive Path invisible, so that it is only drawn as the
instances; the new prototype keeps the visibility the prim had. Other prims of the
scene that reference it are hidden with it.

## Animation

When the input's `protoIndices`, or for By Instance its `ids`, change over time, the
node writes `protoIndices` as time samples at the input's own sample times within the
project's frame range, and at its first frame. A sample that would repeat the one
before it is left out, since the value holds until the next sample. Otherwise, or when
every sample is the same, it writes a single value.
