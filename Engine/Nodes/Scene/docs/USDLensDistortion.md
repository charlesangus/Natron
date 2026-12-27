# USDLensDistortion

Authors a lens distortion, a model, maps or both, on the cameras of its scene
input that Prim Pattern (`primPattern`) selects, in its own layer; nothing the input authors is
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

USDLensDistortion is where a camera's lens is authored. The Lens group holds the lens knobs: Model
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

## Maps

The lens can also carry an undistort map and a redistort map:

- The undistort map lives in undistorted space; its red and green channels hold
  the distorted plate position each pixel reads. Applied to a plate as an STMap,
  it undistorts the plate.
- The redistort map lives in distorted space and holds undistorted positions.
- (0, 0) is the bottom left of the reference format, the map's display window;
  overscan lives in its data window. Alpha 0 means the pixel has no position.
- The display window spans the width of the camera's full aperture and keeps its
  own aspect ratio, taken with Pixel Aspect Ratio, or with the map's own pixel
  aspect ratio while that is 1.
- With one map only, nodes applying the lens use its numerical inverse, at the
  map's resolution, for the other direction.

Each direction comes from its image input, Undistort Map or Redistort Map, when
one is connected, or else from Undistort Map File (`undistortMapFile`) or
Redistort Map File (`redistortMapFile`): a connected input wins over the file of
its direction. A connected image is authored as a `natron://` live image, one
per frame when the image changes over time and once otherwise; USDWrite exports
it as an EXR with Export Live Textures, and otherwise writes the URI, which only
the session that wrote it resolves. A file is authored as an asset path, made
absolute; USDWrite rewrites it like any other asset path. A file is read as a
single image, the same at every frame; an image sequence goes through the input.

Map Type (`mapType`) says how both maps hold positions: STMap (`stmap`, the
default) holds normalised positions; IDistort (`idistort`) holds displacements
from each pixel's centre in reference pixels, multiplied by IDistort Scale
(`idistortScale`, default 1, shown for IDistort only). Neither is animatable,
and both are written only with a map.

Model offers None (`none`) after the models: the lens then has maps alone, and
no parameter knob shows. With a model and maps, nodes applying the lens use the
model and the maps are informational.

A map file that does not resolve, or a connected image that cannot be rendered,
sets a warning; the map is authored anyway, and nodes applying the lens fail
where it is missing. Model None with no map sets a warning too: the lens
distorts nothing.

## Updates and failures

The node re-authors its layer when the cameras the pattern matches change, with
Append when the lenses they list in the input change, or when an image on a map
input changes; other edits upstream keep the layer.

A pattern that matches no prim passes the input scene through unchanged and sets
a warning on the node. A pattern that matches only prims that are not cameras, or
an empty pattern, passes the scene through without a warning. A pattern entry
that is not an absolute path, a Lens Name that is not a prim name, or a Lens Name
that names a prim of another type under a matched camera sets a node error and
the scene action fails.

In a viewer that leaves payloads unloaded, only cameras in loaded prims are
matched; renders load everything.

Tolerance: none recorded.
