# USDMaterialBuilder

Builds one UsdShadeMaterial, at Prim Path, from a network of shader nodes inside
it. Dive into the node to add shaders and connect their ports. The builder is
not a pass-through: its scene holds the material and nothing else, and its own
inputs are images, not scenes.

## Output node

A builder made from the nodes menu starts with one Output node, which cannot be
deleted and cannot be duplicated. It has one terminal per renderer and role
(`cycles_surface`, `cycles_volume`, `cycles_displacement`, `moonray_surface`,
and so on), and `preview_surface`. Each connected terminal becomes one output of
the material for that renderer, under a scope named after the renderer
(`/Wood/cycles`, `/Wood/moonray`), holding only the shaders the terminal
reaches. A loaded project holds the nodes it was saved with; nothing is added on
load.

## Preview

The viewport (Storm) and any renderer without a network of its own draw the
material's universal surface, `outputs:surface`, which holds a
UsdPreviewSurface network under `/Wood/preview`.

Connect the Preview Surface terminal to build that network by hand, from the
USD Preview shaders (Usd Preview Surface, Usd UV Texture and Usd Primvar Reader
Float 2, in the Tab menu's USD Preview target). The material then has exactly
that network as its preview.

With the Preview Surface terminal empty, the builder translates one of its own
surface networks into a preview, and keeps it in step: a knob edit, an
animation or an image change updates it as it updates the renderer's network.
The source is fixed per material, whatever renderer draws the scene: the Cycles
surface when `cycles_surface` is connected, else the MoonRay surface. With
neither connected there is no preview.

The translation is an approximation:

- Only the surface shader's own knobs are read, through a fixed table per
  shader: for Principled BSDF, Base Color, Metallic, Roughness, IOR, Alpha,
  Coat Weight and Coat Roughness, and Emission Color times Emission Strength.
  Everything else (subsurface, sheen, transmission, anisotropy, thin film,
  specular tint, ...) is left out, so editing it leaves the preview unchanged.
- A mapped knob fed by an image texture (Cycles' Image Texture, MoonRay's
  ImageMap or UsdUVTexture) reads that texture's file, or the builder's input
  image the texture reads, through a UsdUVTexture on the mesh's `st`
  coordinates. Its mapping, projection and any node between the texture and
  the shader are left out.
- A knob fed by any other node keeps its own value.
- A mix or layer shader (Mix Shader, Add Shader, MoonRay's layer, mix and switch
  materials) previews its first branch only, and the node warns.
- A surface shader with no translation (Cycles Hair BSDF, Holdout, volumes, ...)
  previews as flat grey, and the node warns, naming it.
- Displacement and volume terminals have no preview.

## Images

Connect an image to one of the builder's inputs and, inside, an Input node to
the file port of an image shader: Cycles' Image Texture and Environment Texture,
MoonRay's ImageMap, ImageNormalMap, UsdUVTexture and the projection maps
(ProjectCameraMap_v2, ProjectCameraNormalMap, ProjectPlanarNormalMap and the
ProjectTriplanarMap and ProjectTriplanarNormalMap face textures), or the USD
Preview Usd UV Texture. An OpenVdbMap reads a volume file, not an image, so its
texture takes no Input. Only those file ports take an Input, and an Input feeds nothing else. The port authors a `natron://`
URI for the image, which changes with the image's content, so renderers read
the current image without writing a file. The image shader is told its texels
are linear, as Natron images already are: Cycles' colour space is `raw`,
MoonRay's gamma is off and UsdUVTexture's source colour space is `raw`. With nothing connected to the builder's input there,
the shader keeps its file parameter and the node warns.

## Groups

Choose Group from the Tab menu (Shader > Structure) to keep part of a network in
one node. A Group has a port for each
Group Input and Group Output inside it, shows the values of its unconnected
inputs on its panel, and nests. It is authored as a UsdShadeNodeGraph under the
renderer's scope. A Group is only made inside a builder, and a builder cannot be
made inside a Group. See Group.

## Promoted parameters

Right-click a shader parameter inside the builder and choose Promote to builder
to put it on the builder's panel. A promoted parameter is authored once, as an
input of the material itself (`inputs:<name>`), with the builder's value or its
animation as time samples; the shader input connects to it and holds no value
of its own. To drive another shader parameter of the same type from it,
right-click that parameter and choose it under Connect to builder parameter.
When the material already has an input of that name of another type, from a
Parameter node or another promoted parameter, the shader input is not connected:
it keeps its own value, and the builder warns, naming the input and its shader.

A Parameter node (Shader > Parameter) does the same from inside the network: wire
its output into as many shader inputs as it should drive, in any renderer's
network, and check Show On Builder Panel to add its control to the builder's
panel.

## Presets

The nodes menu, under USD > Materials, offers builders that start with a surface
shader wired to the Output node:

- USD Cycles Principled BSDF Builder: a Principled BSDF on `cycles_surface`.
- USD MoonRay Dwa Base Builder: a DwaBaseMaterial on `moonray_surface`.
- USD MaterialX OpenPBR Builder: an `open_pbr_surface` on `mtlx_surface`.
- USD MaterialX Standard Surface Builder: a `standard_surface` on `mtlx_surface`.

## MaterialX

The Output node's `mtlx_surface` terminal (and its MaterialX displacement and
volume terminals) takes a network of MaterialX nodes. Each connected terminal is
authored under a scope named `mtlx` (`/Wood/mtlx`), like the other renderers'.

- MaterialX nodes are in the Tab menu under Shader > MaterialX, one node per
  MaterialX node name, such as `add`, `mix`, `open_pbr_surface` or
  `standard_surface`.
- Each node has a Node Type knob that picks its data type (float, color3,
  vector3, and so on). A node you have not typed yet takes its type from the
  first node you connect to it. Changing the type afterwards keeps the values
  that still fit and cuts the links that no longer do; Undo brings back the old
  type, the values and the cut links.
- MaterialX nodes and the other renderers' nodes do not connect to each other.
  A MaterialX network feeds only the MaterialX terminals, and the other
  terminals take only their own renderer's nodes.
- Parameter nodes and promoted parameters work with MaterialX networks too: a
  Parameter can drive any MaterialX input of the same type, and the builder
  authors it as an input of the material.

Storm draws a MaterialX material natively. Cycles and MoonRay render it through
a translation to their own shaders. A MaterialX node a renderer cannot
translate makes the material render magenta in that renderer, and the builder
warns, naming the node.

## Viewing nodes

Every new builder, and every shader Group, holds a Viewer of its own, wired to
its Output node. It cannot be deleted, and a second Viewer in the same graph is
refused. Its viewer tab is shown only while the builder's graph is open: dive
in (or choose Edit) and the tab appears beside the current viewer; close the
graph and it goes away. Builders saved before this have no Viewer, and loading
one does not add one.

Select a node and press 1 to show it as input A, or Shift+1 for input B; the
Viewer's wipe compares them. You can also drag the Viewer's pipe onto a node.
Nodes inside a shader Group can be viewed the same way.

The picture is drawn on a shape, by a renderer, and a toolbar row under the
viewer's own controls sets how. The row shows while input A is a shader node.

- Shape: Tile (a flat square), Sphere or Shader Ball. The Shader Ball is a
  hollow ball with a wedge cut from its top, so its walls, inside and a grey
  core show, on a pedestal whose thin rim, tapering fin and flat shoulder show
  transmission, subsurface and texture scale. Lit, it stands on a checkered
  ground; the ground and core keep a neutral grey look whatever is viewed.
- Renderer: Storm, Cycles or MoonRay. Cycles nodes always draw with Cycles,
  MoonRay nodes with MoonRay and preview nodes with Storm, so the choice
  matters only for MaterialX nodes, which use Storm unless you pick another.
- Resolution: the side of the picture in pixels.
- Samples: how many samples a lit picture renders.
- UDIM Tile: which UDIM tile of the textures the node reads is shown.
- UDIM All: shows every tile the node reads in a grid, the first tile at the
  bottom left; tiles with no file are empty. It applies to the Tile only; on a
  Sphere or Shader Ball the row says so and tile 1001 is shown.
- Size: scales the shape in the picture.
- Environment: the image that lights a lit picture; it is disabled for values.
- Light Rotation: turns the lights, the Environment image or the built-in
  rig, around the shape's up axis.
- Light Tilt: tilts the lights towards or away from the camera.
- Reset Lights: sets Light Rotation and Light Tilt back to 0.

Dragging in the Viewer of a lit picture turns the lights: left and right sets
Light Rotation, up and down sets Light Tilt, and one undo puts back the whole
drag. Double-clicking the Viewer resets both.

Values and patterns are shown exactly and unlit: what you see on the Tile is
the node's value, with no lighting or tone mapping. BSDFs and surfaces, and the
Output node, are lit by the Environment and show the material as it will
render, through the Output terminal's own renderer.

A node with several outputs shows each as a layer of the Viewer, named after
its port. Pick one in the Viewer's layer menu, or drop the Viewer's pipe on the
output port you want. Showing a node that has no such layer goes back to its
colour. A and B can hold different nodes, so the wipe compares two outputs.

When a picture cannot be what you asked for, the Viewer shows a message that
names the node and the reason. It appears for an output that has no picture, a
MaterialX node the chosen renderer cannot translate (drawn in the renderer's
own fallback), a texture file or UDIM tile that is missing, a UDIM texture
read by a MaterialX node in Storm (Storm cannot draw it; choose Cycles or
MoonRay), UDIM All on a Sphere or Shader Ball, and a renderer that is missing or cannot start. The
message goes away once the cause does.
