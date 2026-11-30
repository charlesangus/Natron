# USDWrite

Writes its scene input to one USD file: `.usda` for text, `.usdc` for binary, and
`.usd` for binary under the name every USD application opens. Like Write it is
an output node: the Render button, the render queue and `NatronRenderer -w`
run it. Whatever the frame range, a render writes the file once, holding the
time samples of the whole range. An existing file is overwritten. The node's
output is its input, unchanged.

Frame Range sets the frames written: the project's range (the default) or First
Frame to Last Frame. Time samples outside it are dropped, after samples are added
at its ends with the value the animation had there, so the animation over the
range is unchanged. The file's start and end time codes are the range's, and its
time codes per second, up axis, meters per unit and default prim are the
scene's.

Export Mode sets what goes into the file:

- Layered (the default) flattens every layer the project's nodes authored into
  the file, and keeps the USD files the scene reads (USDRead's) as sublayers
  with the time offsets they were read with. Those files are referred to, not
  copied, and their own time samples are not clipped. Every layer keeps its
  strength: what the nodes authored above the strongest file goes into the written file, and what
  they authored below a file goes, flattened, into a file of its own beside it
  (`name_layer1.usda`, `name_layer2.usda`, ... for `name.usda`), sublayered in
  its place. A file the scene reads above an authored edit still overrides it.
- Flattened bakes the whole composed scene, the files it reads included, into
  the one file, which then stands on its own.

Asset Paths sets how the file refers to other files (the sublayers of Layered
mode, references, textures and other asset-valued attributes): relative to the
written file's directory (the default), with `./` in front unless they start
with `..`, or absolute. A path that cannot be made relative is written absolute.
URIs a resolver handles are kept as they are. The nodes author the paths their
file knobs name made absolute (a relative one against the project's directory,
or the working directory for an unsaved project), so a relative path in the
written file resolves from the file's own folder.

Export Live Textures (on by default) writes the images USDPreviewSurface's image
inputs feed the scene (its `natron://` live textures, which only the running
Natron session can read) to OpenEXR files in a folder named after the whole file
name, `name.usda_textures` beside `name.usda`, so `name.usda` and `name.usdc` in
one folder keep their textures apart, and points the texture paths at them,
following Asset Paths. Each is `<node>_<layer>.exr` for an image that does not
change over time, and `<node>_<layer>.####.exr`, one per frame of the range with
its frame number, for one that does, the path time-sampled per frame. A UDIM set,
an image whose source declares its tiles at any frame, is written as a file per
declared tile, `<node>_<layer>.udim.<tile>.exr`
(`<node>_<layer>.udim.<tile>.####.exr` when it changes over time, with the tiles
it declares at each frame), each rendered for its tile, and its path becomes the
matching `<UDIM>` path, such as `./name.usda_textures/<node>_<layer>.udim.<UDIM>.exr`.
A frame at which the set declares no tiles, or a declaration that does not parse,
has no files, so the set shows nothing there, and a warning names those frames. A
tile that cannot be rendered is named in a warning and its file is not written.
Since a `<UDIM>` path finds its tiles by looking for their files, the export lists
the tile files it writes in `.natron-udim-tiles` in the textures folder, and once
the USD files are written it removes the tile files an earlier export listed that
this one did not write, such as a tile no longer declared or one that failed. A
file it did not write is never removed. A texture spans the image's
format and its data beyond it, overscan included. The files are half-float RGBA, ZIP-compressed, with straight colour rather than
premultiplied, of the project's first view. They are written before the USD files,
so a texture that fails leaves the earlier USD files as they were. Off, the
`natron://` paths are written as they are, and the node warns that the file is not
portable. A `natron://` path whose source is no longer available, such as one read
from an earlier file, is written as it is with a warning saying so. A texture
whose node was deleted is left out, whether or not live textures are exported:
the input it fed keeps the material's own value, such as its Diffuse Color, and
the node warns, naming the material.

A USDProject3D projection is written for renderers other than Storm as an
unlit UsdPreviewSurface. Bake To Texture (`bakeToTexture`, off by default) sets
how it reaches a mesh that has UVs of its own (`primvars:st`):

- Off, the mesh's `st` is replaced by the projection's, which reads the
  projected image directly, and no texture file is written.
- On, the mesh keeps its own `st`, and the projection is baked, as it shows
  live, into UDIM OpenEXR files the material's surface reads through that
  `st`. The bake does not test occlusion: a face hidden from the camera by
  another part of the mesh takes what the live shader shows it, and faces
  behind the camera take the projection's Outside colour. The colour is
  straight, not premultiplied, since the surface also takes the tile's alpha as
  its opacity. The islands are padded by 4 texels, so a renderer filtering the
  files finds no black at their seams. A projection that changes over the frame
  range (the camera, the image or the mesh moves) is baked once per frame, its
  texture path time-sampled per frame.

A mesh without `st` is given the projection's `st` either way. Bake Texture Path
(`bakeTexturePath`) names the files, one per group and UDIM tile: relative to
File's folder, `<UDIM>` for the tile number, `<file>` for File without its
extension and `<group>` for the group, named as USDBakeTextures names its
groups (`/World/Box` gives `World_Box`). The default,
`<file>_textures/<group>/proj.<UDIM>.exr`, gives
`scene_textures/World_Box/proj.1001.exr` for `scene.usda`. A per-frame bake
places the frame where a frame token such as `####` is, and without one inserts
it before `.exr` (`proj.1001.0001.exr`). Bake Grouping (`bakeGrouping`) is Per
Mesh (the default), each mesh baking its own set, or Per Material, the meshes
bound to one material sharing one set, where the later mesh in the scene wins
an overlap in UV. A material whose meshes do not all read one set keeps its own
surface for the meshes given the projection's `st`, and each set is read by a
material of its own beside it, `<material>_<mesh>_bakedTexture` per mesh or
`<material>_bakedTexture` per material, bound to its meshes directly; those
meshes are excluded from the original material's collection bindings, which
would otherwise win over the direct binding. Bake Resolution
(`bakeResolution`, 1024 by default) is the width and height of each tile. The
exported scene refers to the files as Asset Paths says. Missing folders are
created and existing files are overwritten. The warnings about faces behind the
camera, overscan and projection controls the export ignores are not given for
meshes baked to texture.

A layer already open on a written file, such as a USDRead of it, is reloaded in
place, so every viewer and node reading it shows the new content.

The node sets an error, and the render fails, when File is empty or does not end
in a USD extension, when the input scene fails, when Layered mode would
overwrite a file the scene reads, or when a live texture whose node exists
cannot be rendered or written. With Bake To Texture on, it also fails when Bake
Texture Path is empty, holds no `<UDIM>` or does not end in `.exr`, or when
Bake Resolution is below 1.

Tolerance: none recorded.
