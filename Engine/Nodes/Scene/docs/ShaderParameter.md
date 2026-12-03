# Parameter

A Parameter is a value of the material rather than of one shader. Add it inside a
USDMaterialBuilder and wire its output into any shader input it can feed, in any
renderer's network. The material carries the value once, as its input
`inputs:<Parameter Name>`, and every shader input the Parameter feeds connects to
that input instead of holding a value of its own. A look or override further down
the scene can then change the value on the material without opening the network.

## Type and value

**Type** picks Float, Integer, Boolean, Vector, Color or String. Only the value
control of that type is shown, and the output's type follows it, so the node
offers only the shader inputs it can feed. An animated value is written as time
samples on the material's input.

When a wired shader input reads the value as another type (a Float feeding a
colour input, say), the input still connects and the builder warns, as it does
for other connections that convert.

## Name

**Parameter Name** is the name of the material's input. It defaults to the node's
name, made into a name USD can hold, and follows the node when it is renamed
until you edit it. Two Parameters of one builder sharing a name make one
material input holding the first one's value, and the builder warns.

## Show on the builder's panel

**Show On Builder Panel** adds a control named after the parameter to the
builder's own panel. Editing the control or the Parameter's value changes both.
Unchecking it removes the control, unless other shader parameters were connected
to it with Connect to builder parameter. If the builder already has a parameter
of that name, nothing is added and the Parameter warns: rename it to show it.
