# USDRetimeInstances

Shifts and scales the timing of the animation of single instances, so that many
copies of one animated asset, such as plants in the wind or a crowd, do not move in
step. The node authors everything in its own layer; nothing the input authors is
deleted.

Type says what the instances are:

- Point Instancer (the default): instances of a point instancer, picked by index.
- Native Instances: prims that bring in their content through references, such as
  instanceable prims, picked by path.

## Instances

For point instances, write the path of the instancer and then the indices of its
instances in angle brackets: `/World/inst<3>` is one instance, `/World/inst<0 2 5-7>`
several and `/World/inst<*>` every one. A path without angle brackets, or a pattern
such as `/World/inst*` that matches point instancers, gives every instance of each.
Indices are counted at Evaluation Frame, and each instance is followed by its id at
other frames.

For native instances, write the paths of the prims, or a pattern. A pattern only
matches prims that have references.

## Timing

With Retime Method set to Frame Offset And Time Scale, an instance with frame offset
`o` and time scale `s` shows at frame `f` what its prototype shows at frame
`(f - o) / s`. An offset of 10 delays the animation by 10 frames; a scale of 2 plays it
at half speed and 0.5 twice as fast. Use Frame Offset and Use Time Scale turn either
part off. A time scale of 0, or a value that is not a number, leaves the instance as it
is, with a warning.

With Explicit Frame, an instance shows at every frame what its prototype shows at the
frame its value gives. A frame outside the prototype's animation shows the value USD
holds there, its first or last sample. Values from primvars and from the External
Geometry input are read at every frame, so they can be animated themselves. Values from
Instance Values apply at every frame.

Quantize rounds frame offsets and explicit frames to multiples of its value, 1 frame
by default, so that instances share fewer retimed prototypes. 0 keeps them exact. Time
scales are not rounded, so every distinct time scale gets its own retimed prototypes.

## Retime Using

- Internal: the values written in Instance Values, one line each. A line starts with
  the absolute path of what it retimes, with the indices of point instances in angle
  brackets as in Instances but without patterns, then name=value pairs named as in
  Frame Offset Attribute, Time Scale Attribute and Explicit Frame Attribute:

  ```
  /World/inst<0-9> frameoffset=12
  /World/inst<10> frameoffset=-4 timescale=0.5
  ```

  Later lines win over earlier ones, and lines starting with `#` are skipped. Instances
  no line names are left as they are. For native instances, a line starts with the path
  of a prim. A name that no attribute control in use gives is reported in a warning.
- External Geometry: point attributes of the geometry connected to the External
  Geometry input, read at Evaluation Frame, named by the Attribute controls. Point `n`
  gives the values of instance `n`, or, with Match By ID, the point whose `id` attribute
  equals the instance's value in the instancer's `ids` gives them; an instancer without
  `ids` is matched by index. When the points have a string `path` attribute, only
  those whose path is the instancer's are used; native instances take the
  lowest-numbered point whose path is theirs, and otherwise the point whose number, or
  id with Match By ID, is the prim's place in the sorted list of matched paths. Group
  restricts the points read to a point group. Geometry that does not change over time
  is read once.
- Primitive Properties: primvars named by the Primvar controls, on the instancer with
  one value per instance or a single value for all, or on each native instance. Global
  Frame Offset is added to every instance.
- Random Values: every selected instance gets one of Frame Offset Variations offsets
  evenly spread from Frame Offset Min to Frame Offset Max, plus Global Frame Offset, and
  one of Time Scale Variations scales from Time Scale Min to Time Scale Max. The pick
  depends on the seed and on the instance's id, so it stays the same when other
  instances come and go. Distribution is Uniform, where every value is as likely, or
  Normal, where values near the middle of the range are the most likely. Random Values
  always use a frame offset and time scale.

Global Time Scale multiplies every time scale.

## What is retimed

Retime Prototypes, on by default, retimes the animation inside the prototypes. For a
point instancer, each animated prototype gets one copy for each distinct timing its
instances use, at `<instancer>/RetimedPrototypes/<prototype>_<n>`. The copy is an
internal reference to the prototype with a layer offset, so it costs little. The
instancer's `prototypes` gets the copies added after its own prototypes, and its
`protoIndices` point the retimed instances at them. `protoIndices` get a sample only
where they change: where the input's `protoIndices` or `ids` have samples, and, with
Explicit Frame, where the timing changes from frame to frame within the project's frame
range. When they never change they are written once, without samples. A prototype with
nothing animated inside it gets no copy. For a native instance, the prim's own
references are replaced by the same references with the timing applied, keeping the
time codes per second of the referenced layer.

Only Affect Retimed, on by default, leaves instances whose timing changes nothing on
their own prototypes. Off, they get a copy too.

Retime Transforms also retimes the motion of each instance: the `positions`,
`orientations`, `orientationsf`, `scales`, `velocities`, `accelerations` and
`angularVelocities` of a point instancer that are animated, or the transform of a
native instance, which is then written as a single matrix. A time scale `s` divides
`velocities` and `angularVelocities` by `s` and `accelerations` by `s * s`, so that
motion blur follows the retimed motion; they are retimed even when not animated when an
instance has a time scale. Retime Primvars retimes animated primvars with one value per
point instance, or all animated primvars of a native instance. Indexed primvars are
written flattened.

On a point instancer, both are written only at the times the result can change within
the project's frame range: its two ends, the input's own samples, and the times at which each retimed
instance reaches one of those samples. In between, the result interpolates as the
input does. When those times are more than the project's frames, every frame is
sampled instead, along with the input's own samples. With Explicit Frame, every frame
is sampled. A native instance is sampled at every frame and where it reaches one of
its own samples. A value that stays the same is written once.

## Limits

- A native instance whose reference comes from somewhere other than its own opinions,
  such as from inside a variant, is skipped with a warning, as is one with an internal
  reference written in a layer the scene does not own.
- With Explicit Frame, native instances use the value at Evaluation Frame for every
  frame.

## Errors and warnings

- A line of Instance Values that cannot be read is an error, naming its line.
- External Geometry with nothing connected, or points without the named attribute,
  leave the instances as they are, with a warning.

Tolerance: none recorded.
