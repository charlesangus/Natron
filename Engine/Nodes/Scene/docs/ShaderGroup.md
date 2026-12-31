# Group

A Group holds a network of shader nodes and shows as one node, with a port for
each Group Input and each Group Output inside it. Make one from the Tab menu or
the nodes menu (Shader > Structure) inside a USDMaterialBuilder, then Shift and
double-click it to dive in. A new Group holds one Group Input (`in`) wired to one
Group Output (`out`), which you retype, rename and wire to the shaders you put
between them.

A Group works in every renderer's network, and in MaterialX. Groups nest to any
depth, and one Group can be used in each renderer's network of the builder. A
Group is only made inside a builder or another Group, never in the main graph,
and a builder cannot be made inside a Group.

## Group Input and Group Output

A **Group Input** is one input of the Group: inside, its output carries what the
Group's input reads. A **Group Output** is one output of the Group: it carries
what its input reads. Both are listed in the Tab menu inside a Group and nowhere
else.

- **Port Name** names the Group's port, made a USD identifier. Empty, the port
  takes the connector's own label.
- **Type** is the port's type, and the type of the connector's value port.

## Types

The Type menu lists every type of every renderer, each with the renderers that
use it, such as `color (Cycles)`. The types are the renderers' own:

- Cycles: float, int, boolean, color, vector, point, normal, string, closure,
  and the array types.
- MoonRay: Float, Int, Bool, Rgb, Vec2f, Vec3f, Vec3d, String and the vector
  types, Mat4d, and the shader types Material, DwaBase and its layerable
  variants, Map and Displacement.
- USD Preview: float, int, color3f, float2, float3, float4, normal3f, point3f,
  vector3f, string, asset, token and the surface terminal.
- MaterialX: float, integer, boolean, vector2 to vector4, color3, color4,
  matrix33, matrix44, string, filename and geomname, and the shader types
  BSDF, EDF, VDF, surfaceshader, volumeshader, displacementshader,
  lightshader and material.

Ports connect as the shaders' ports do: a Group Output typed BSDF takes a BSDF
and refuses a color3.

### Typing from the first connection

A Group Input you have not typed takes its type from the first shader input you
connect it to inside the Group. A Group Input that already feeds something keeps
its type, and so does the Group Input of a new Group, which starts out connected
to the Group Output: disconnect it first, or choose its Type by hand.

A Group Output you have not typed takes its type from the output connected to
it, as long as nothing outside the Group reads its port.

Choosing a Type by hand keeps it, and Undo brings back the old type and lets
connections pick it again. Changing a type cuts the connections that no longer
fit.

## Values on the Group's panel

Each Group Input with a type that has a value (float, int, boolean, color,
vector, string, filename and so on, not the closure, BSDF and array types) shows
its value as a control on the Group's panel, named by its Port Name, in port
order. Edit it there, or on the Group Input: the controls are one and the same.
The value is used while the Group's input is not connected, and an animated value
is authored as time samples.

A Group Input with no control, because its Port Name is not a valid script name
or because the Group's panel already has a control of that name, makes the
Group warn; give its Group Input another Port Name.

## Images

A Group Input whose type is a file type (MaterialX `filename`, USD Preview
`asset` or `string`, Cycles and MoonRay `string`) can feed the file port of an
image shader inside the Group. Connect an Input node of the builder (one of the
builder's image inputs) to that port of the Group, and the shader reads the image
as it does from an Input node directly. Input nodes themselves stay outside
Groups.

## What is written

A Group is written as a UsdShadeNodeGraph, under the renderer's scope
(`/Wood/cycles/Group1`), holding its shaders and any nested NodeGraphs. Each
Group Input is an interface input of the NodeGraph with the panel's value, and each
Group Output is an output of the NodeGraph, connected to what it reads. The
shaders inside connect to those, so the material's terminal reads the
NodeGraph's output. Parameter nodes and promoted parameters inside a Group pass
through each NodeGraph to the material's input. The builder is frame-varying
when a knob inside a Group is animated.

## Warnings

- A Group Output with nothing connected to it warns, naming the Group and the
  output.
- A Group Input with no control on the panel (see above) warns.
