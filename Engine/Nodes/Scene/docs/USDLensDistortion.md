# USDLensDistortion

Authors a parametric lens distortion on the cameras of its scene input that Prim
Pattern (`primPattern`) selects, in its own layer; nothing the input authors is
deleted. The pattern is a USD path expression: absolute prim paths whose names
may use `*` (any run of characters) and `?` (any one character), `//` for any
depth, and set operators. Matches that are not cameras (`UsdGeomCamera`) are
skipped without a warning. The node does not touch colour.

On each matched camera the node defines a `NatronLens` prim named Lens Name
(`lensName`, default `lens`) as a child of the camera, and adds it to the
camera's `natron:lenses` as Add To Lenses (`addToLenses`) says:

- Append (the default) lists the lens after the lenses the camera already lists
  in the input, which stay first; the first is the camera's default lens. A lens
  the camera lists already keeps its place.
- Replace makes the lens the only one the camera lists.

The camera itself is only overridden: its type and attributes stay as the input
has them. A lens of the same name the input already defines is overridden by the
node's values.

The Lens group holds the lens knobs USDCamera's Lens Distortion group has. Model
(`model`) chooses the distortion model and shows only the parameter knobs that
model uses, under the same script names, labels and defaults as
LensDistortion's. Use Camera Intrinsics (`useCameraIntrinsics`) lets a 3DE model
take its focal length, filmback, lens-centre offset and focus distance from each
camera. Reference Size (`referenceSize`, default 0 by 0) is the size in pixels of
the camera's full aperture the lens was solved for, with Pixel Aspect Ratio
(`pixelAspectRatio`, default 1); a Reference Size whose aspect differs from a
camera's aperture warns where the lens is read.

Source Node (`sourceNode`) lists the LensDistortion nodes of the node's group,
and Copy From LensDistortion (`copyFromLensDistortion`) copies the chosen node's
Model and every parameter knob into the Lens group in one undo step: values,
keyframes and expressions, in every dimension. A source that reads its
parameters from a file passes on the values it read (C3, C5, Center and Squeeze),
never the file. Use Camera Intrinsics, Reference Size and Pixel Aspect Ratio keep
their values. The list is refreshed when the project loads and when the button
is pressed, which sets a warning when the chosen node is gone or none is chosen.

A parameter knob that is animated (keyframes or an expression) is written as a
time sample at every frame of the project range; any other is written as a
single value. Model, Use Camera Intrinsics, Reference Size and Pixel Aspect Ratio
are not animatable. Every matched camera gets the same values.

The node re-authors its layer when the cameras the pattern matches change or,
with Append, when the lenses they list in the input change; other edits upstream
keep the layer.

A pattern that matches no prim passes the input scene through unchanged and sets
a warning on the node. A pattern that matches only prims that are not cameras, or
an empty pattern, passes the scene through without a warning. A pattern entry
that is not an absolute path, a Lens Name that is not a prim name, or a Lens Name
that names a prim of another type under a matched camera sets a node error and
the scene action fails.

In a viewer that leaves payloads unloaded, only cameras in loaded prims are
matched; renders load everything.

Tolerance: none recorded.
