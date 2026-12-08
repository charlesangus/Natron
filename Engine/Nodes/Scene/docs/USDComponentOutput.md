# USDComponentOutput

Assembles a USD component from the parts upstream. Feed it the stack a
USDComponentGeometry starts, with USDComponentMaterial and
USDComponentGeometryVariants nodes after it. The node sorts the layers of its
**Scene** input into the component's geometry, its materials, and every other edit,
leaving out the layers flagged as context: those under a USDLayerBreak and the
layers that only show a variant in the viewer. Each part is flattened into one
layer.

The node's output is the component itself: a root prim of kind `component`, with
its asset info and a payload holding the parts, stacked on its own. A USDReference
takes it as its **Source** input, and the viewer shows it under the root prim, with
the payload loaded as the viewer's load set decides.

- **Root Prim** is the name of the component's root prim, which holds everything
  the parts author under `/ASSET`. It follows the node's name until you type
  another.
- **Class Inherits** makes the root prim inherit from `/__class__/<Root Prim>`, so
  that a scene using the component can override every instance of it at once.
- **Instanceable** marks the root prim instanceable, so that the copies of the
  component in a scene share one prototype.
- **Set Default Variants** selects a variant of every variant set of the component,
  on its root prim and in each part.
- **Default Geometry Variant** and **Default Material Variant** are the variants
  of the geometry's and the materials' variant sets selected by default. The menus
  list the variants upstream. Any other variant set, and either of these while its
  menu is empty, defaults to its first variant.
- **Asset Name** is the name the component's asset info gives it. Empty takes the
  root prim's name.
- **Asset Version** is the version the asset info gives it. Empty authors none.

The node checks the component as it composes. A component without geometry, an
invalid variant set or variant name, two nodes authoring the same variant, or a
default variant that no part has is an error. Prims outside `/ASSET`, which are
left out, and prims below the root with a model kind of their own are warnings.

## Writing the folder

Rendering the node writes the component's folder. Everything is checked and built
in memory first: when a check fails, no file is written.

- **Location** is the component's top file. Its directory is the component's
  folder. It defaults to `assets/<Root Prim>/<Root Prim>.usd` and follows Root Prim
  until you type another.
- **Payload Layer**, **Geometry Layer**, **Material Layer** and **Extra Layer** name
  the files of the payload and the parts, relative to Location's directory and
  inside it.
- **Path Mode** says how the files refer to files outside the folder: relative or
  absolute. The component's own files always refer to each other relatively, so
  the folder can move as a whole.
- **Frame Range**, **First Frame** and **Last Frame** are the frames whose time
  samples are written, as USDWrite's are.
- **Export Live Textures** renders the images the materials read from the node
  graph to OpenEXR files, as USDWrite does.
- **Variant Layers** also writes a file per variant of **Variant Layers Set** into
  **Variant Layers Directory**. Each one sublayers the top file and selects its
  variant. The Asset Gallery lists variant layers only in the default directory,
  `variants`.
- **Record Dependencies** lists every file the payload brings in, in the root
  prim's asset info as `payloadAssetDependencies`.

Two layer names that are the same file, a layer named like Location, or a
Location or layer the input scene reads is an error.

### Thumbnail

Once the layer files are written, the node writes `thumbnail.png` beside the top
file: an 8-bit RGBA PNG with straight alpha, in the colourspace the project gives
8-bit files (the config's file rules first), tagged with it.

- **Thumbnail Mode** says where the thumbnail comes from:
  - **None** writes none, and removes a `thumbnail.png` an earlier write left.
  - **File** takes **Thumbnail File**. A PNG is copied byte for byte; any other
    image is read, converted from the colourspace a Read would take for it, and
    written as a PNG.
  - **Thumbnail Input** renders the image connected to the
    **Thumbnail** input at **Thumbnail Frame**, over its region of definition.
    With nothing connected no thumbnail is written, with a warning saying so.
  - **Automatic**, the default, renders the component just written, as a USDReference would
    load it: its payload loaded, its default variants selected, its render
    purpose shown. See below.
- **Thumbnail File** is the image File mode makes the thumbnail from.
- **Thumbnail Frame** is the frame the thumbnail shows: of the Thumbnail input,
  or of the component in Automatic mode, where an animated component shows its
  time sample at that frame. It starts at the project's first frame.

#### Automatic

The render composes the written top file under its default prim, keeping its
up axis and other stage metadata, the default lights when they are on, and the
scene of the **Thumbnail Scene** input at Thumbnail Frame. That input can bring a
backdrop or a ground plane, lights, and cameras; its own default prim and up axis
do not replace the component's.

- **Thumbnail Yaw** and **Thumbnail Pitch** place the fitted camera: yaw turns it
  about the up axis, 0 looking along -Z in a Y-up scene and +Y in a Z-up one;
  pitch looks down on the component from above the horizon, or up from below
  when negative.
- **Thumbnail Padding** is the fraction of the image's half-width and
  half-height the fitted camera leaves empty around the component's bounds. The
  camera is fitted to the bounds of the render and default purposes at
  Thumbnail Frame, however small or large they are.
- **Thumbnail Renderer** is the Hydra render delegate that renders the thumbnail.
  Natron Utility, the default, renders on the CPU when there is no GPU, so a
  publish on a machine without a GPU or a display still gets its thumbnail.
  Storm needs OpenGL.
- **Thumbnail Resolution** is the width and height of the thumbnail in pixels,
  512 x 512 by default.
- **Thumbnail Camera** is the path of a camera of the composed scene to render
  through instead, such as one the Thumbnail Scene input brings, its aperture
  grown to Thumbnail Resolution's aspect. Empty, the fitted camera is used.
- **Thumbnail Default Lights** adds a dome light as fill and a distant light as
  key, from above and to the left of the camera, to whatever lights the
  Thumbnail Scene input brings. Off, only those light the component, and with
  none its lit surfaces render black.
- **Thumbnail Background** is what the thumbnail shows where nothing is
  rendered: **Transparent**, or **Colour**, which lays the render over
  **Thumbnail Background Color**, a colour of the project's working space, and
  makes the thumbnail opaque. Either way the render's background is
  transparent, as USDRenderSettings' Transparent Background makes it: dome
  lights light the component without showing behind it.

The render waits for the renderer to finish; cancelling the write stops it.

#### Write Thumbnail

**Write Thumbnail** rewrites only `thumbnail.png`, as Thumbnail Mode says, in the
folder already written at Location; no layer file is touched. It is an error
when the top file does not exist yet, and a warning when Thumbnail Mode is
None. It runs in the background, so the interface stays usable. Pressing it
again, or changing any knob of the node, stops the one still running. Warnings
are the same as a write's.

#### When no thumbnail can be written

A thumbnail that cannot be written is a warning on the node, and the component is
written all the same. That includes a component with no extent at Thumbnail
Frame, a Thumbnail Camera that is not a renderable camera, a Thumbnail Scene
input that cannot be evaluated, a Thumbnail Renderer that is not installed or
cannot run here, and a render that fails. Cancelling the render cancels the whole
write with a warning saying so, and no `thumbnail.png` is written; the files
already written stay as they are.

### Folder layout

With the default names, a component whose Location is `<dir>/<name>.usd`:

| File | Holds | defaultPrim |
|---|---|---|
| `<dir>/<name>.usd` | `/<name>`: kind `component`, asset info (`name`, `identifier` `./<name>.usd`, `version` when set, `payloadAssetDependencies` when recorded), the payload `@./payload.usdc@`, the class `/__class__/<name>` it inherits from when Class Inherits is on, the default variant selections | `<name>` |
| `<dir>/payload.usdc` | `/ASSET`, referencing `@./extra.usdc@` (only when written), `@./mtl.usdc@` and `@./geo.usdc@`, strongest first | `ASSET` |
| `<dir>/geo.usdc` | the geometry under `/ASSET` | `ASSET` |
| `<dir>/mtl.usdc` | the materials under `/ASSET` | `ASSET` |
| `<dir>/extra.usdc` | every other edit under `/ASSET`; written only when there are some | `ASSET` |
| `<dir>/thumbnail.png` | the thumbnail, unless Thumbnail Mode is None or it could not be written | |
| `<dir>/textures/` | the live textures, when exported | |
| `<dir>/<name>_layerN.usd` | layers the parts keep arcs to, when they have any (the extension is Location's) | |
| `<dir>/variants/<name>_<variant>.usd` | with Variant Layers: sublayers `../<name>.usd` and selects `<variant>` on `/<name>` | `<name>` |

`<name>` in file names is Location's base name, and in prim paths Root Prim; they
match by default. A tool reading a folder opens the top file, which names
everything else, rather than looking for the other files by name.

The [Asset Gallery](../../../../docs/asset-gallery.md) lists components laid out this way by their folder name.

Writing again overwrites the files the node names. It removes only the files it
wrote before that it no longer produces: the Extra Layer file when there are no
extra edits, `thumbnail.png` when Thumbnail Mode is None, `<name>_<variant>.usd` files in Variant Layers Directory that this
write did not produce, the `<name>_layerN` files beside the top file, and a top
file `<name>.usd`, `<name>.usda` or `<name>.usdc` of another extension than
Location's, which an earlier write made before Location's extension changed. A
file the input scene reads is never removed; the write warns that it is kept. Every
other file in the folder is left alone. A layer knob renamed since the last write
leaves the file of its old name behind. The written files that are open in the
session are reloaded, so the scenes using them update.

Tolerance: none recorded.
