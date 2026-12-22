# USDShaderTweak

Tolerance: none recorded.

Edits the inputs of the shaders of existing materials, as overs in the node's
own layer, without touching the layers it reads. It suits a published asset
whose looks need a different roughness, a brighter colour or another texture
for one shot, whatever built the materials: a USDMaterialBuilder, a
USDPreviewSurface or a file read by USDRead.

Material Pattern picks the materials, by path or pattern as in the other scene
nodes. Prims it matches that are not materials are left out; with nothing
matched the scene passes through unchanged and the node warns.

A material that reaches the scene through a USDAssignMaterial's Material input
is moved under the project's Materials Scope, so a material made at
`/Looks/Metal` is at `/materials/Looks/Metal` downstream. When the pattern is
a list of paths that match nothing, the warning names the materials in the
scope those paths most likely meant: the same path under the scope, or else
the materials there with the same name.

## Rows

Each row of Tweaks edits one input:

- Shader is the shader's path relative to the material: `Surface`, or
  `cycles/Texture1` for a shader under a scope. Empty, it names the material's
  own interface inputs.
- Input is the input's name, with or without `inputs:`.
- Mode is how the row's value combines with the input's own:
  - Replace sets the input to the value.
  - Add and Multiply add the value to the input's value or multiply it by the
    value, component by component, for number, vector and colour inputs that
    have a value.
  - Swap Image points a texture file input at the image on one of the node's
    Image inputs. A texture file input is an `asset` input, or a `string`
    input that its shader's manifest marks as an image file, such as a Cycles
    `image_texture` `filename`.
- Enabled turns the row on and off.
- Value is the value, a knob of the input's type. Animated values are written
  as time samples.
- Image, shown in place of Value on a Swap Image row, is the Image input whose
  image the texture reads.

A shader input that reads one of the material's own interface inputs, as the
inputs of a USDMaterialBuilder's promoted knobs and Parameter nodes do, has no
value of its own to edit: a row on it edits the interface input instead, so
every shader input reading that interface input changes with it. Pick Input
shows such an input with the interface input's value.

Rows on the same input apply in list order, each starting from what the rows
above it left. Add Tweak appends an empty row. Its Value takes the input's type
once Shader and Input name an input that a render finds, and so does the Value
of any row whose Shader or Input is edited, unless the Value has been set and
converts to the new type. Pick Input lists the materials of the input scene,
their shaders and the shaders' inputs, with their types and values. Picking one
adds a row of its type, set to its value, and fills a blank Material Pattern
with the input's material. Swap With Image 1 to 4 add a Swap Image row instead,
for a texture file input. Materials outside a Material Pattern that is not
blank are greyed. Picking an input of one warns in the picker's status line,
since the row would not reach it, and picking it again adds the row anyway.

Adding a row, with Add Tweak or Pick Input, and removing one are each one undo
step. Undoing a removal brings the row back with its values and animation.

## Image swaps

The node has four Image inputs besides Scene. A Swap Image row authors the
image on its Image input, live from the node connected to it with no file on
disk, as `natron://<node>/rgba?v=<hash>`. The path is the same for an image that
does not change over time. An image that does gets a path per project frame,
written as time samples. Any edit upstream of the image changes the hash, so
viewers and renderers reload it. The renderers read the image before each
frame, as they do the live textures of the material nodes.

A swap row sets the texture to read the image as it is, the way its shader's
manifest describes:

- a `UsdUVTexture` `file` gets `sourceColorSpace` `raw`;
- a Cycles `image_texture` `filename` gets `colorspace` `raw` and `alpha_type`
  `channel_packed`;
- a MoonRay `ImageMap` `texture`, `ProjectCameraMap_v2` `texture` or
  `ProjectTriplanarMap` face texture gets `gamma` off.

A row of its own on one of these inputs wins over the setting. The setting
follows only when the last row on the texture file input is a Swap Image row:
rows apply in list order, so a Replace row below the swap puts a file back on
the input, and the setting is dropped with the image.

A Swap Image row whose Image input has nothing connected is skipped with a
warning. If the source of a live image is deleted, the texture shows magenta,
the missing-texture colour, and the node warns until the source is back.

## Warnings

A row is left out, with a warning that names it, when:

- the shader path or input name is not valid, or the material has no such
  shader or input (no warning with Ignore Missing on);
- the input is connected to another shader's output, which overrides its
  value, or reads an interface input that is itself connected;
- the shader is inside an instance, whose prims cannot be edited;
- the input is an array;
- the value cannot be converted to the input's type;
- the mode is Add or Multiply and the input is not a number, vector or colour,
  or has no value;
- the mode is Swap Image and the input is not a texture file: not an `asset`
  input, nor a `string` input its shader's manifest marks as an image file.

The other rows still apply. The node lists at most 12 warnings and counts the
rest.
