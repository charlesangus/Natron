# USDOpenPBR

Authors an OpenPBR material for quick lookdev, as a scene source with no scene
input. The material prim is at Prim Path, which follows the node's script name
(`/Material1` for a node named Material1) until it is set by hand. Under it the
node authors an `OpenPBR` shader, an `ND_open_pbr_surface_surfaceshader`
MaterialX node, whose `mtlx` surface output is the material's MaterialX surface.

To use the material, connect the node to the Material input of a geometry node.
The geometry node places the material under its own prim (`/Card1/Material1`)
and binds itself to it with `material:binding`, which applies to the geometry's
descendants too unless they have their own. One material node feeding two
geometry nodes gives each its own copy.

## Controls

Every input of the OpenPBR surface is a knob, grouped into one tab per layer of
the material: Base, Specular, Transmission, Subsurface, Fuzz, Coat, Thin Film,
Emission and Geometry. A knob is written to the shader only where it differs
from the OpenPBR default, so an untouched node authors an empty surface. Colours
are in the project working space and are written unchanged: the node does no
colour conversion, and values outside 0 to 1 are kept. Animated knobs are
written as time samples.

- Base: Base Weight, Base Color, Base Diffuse Roughness and Base Metalness.
- Specular: Specular Weight, Specular Color, Specular Roughness, Specular IOR and
  Specular Roughness Anisotropy.
- Transmission: weight, colour, depth, scatter, scatter anisotropy and the
  dispersion scale and Abbe number.
- Subsurface: weight, colour, radius, radius scale and scatter anisotropy.
- Fuzz: Fuzz Weight, Fuzz Color and Fuzz Roughness.
- Coat: Coat Weight, Coat Color, Coat Roughness, its anisotropy, Coat IOR and Coat
  Darkening.
- Thin Film: weight, thickness and IOR.
- Emission: Emission Luminance, in nits, and Emission Color.
- Geometry: Geometry Opacity, Geometry Thin Walled and the shading normal, coat
  normal, tangent and coat tangent. A vector left at zero, the default, is
  unauthored, so the renderer takes the geometry's.

## Textures

Every input but Thin Walled has a Texture file knob in its tab. A file that is
set replaces the input's value with an image read at the bound prims' `st`
texture coordinates. Colour inputs read the file in the colorspace of the
Colorspace menu beside it, which the renderer converts from. Its default is the
colorspace the OpenColorIO config's file rules give the file, else the one
tagged in the file, else the project's default for files of its kind, and it
follows them as they change. The other inputs are read as raw values: a float
input takes the file's first channel, a vector input its first three, and the
normal inputs a tangent-space normal map. The file path is authored as written,
even when it does not resolve; the node then sets a warning that names each such
path, and the renderer draws the surface without that texture.

## Image inputs

The node has eight optional image inputs: Base Color, Base Metalness, Specular
Roughness, Geometry Normal, Coat Weight, Geometry Coat Normal, Emission Color
and Geometry Opacity. A connected input drives the surface input of the same
name live from the image of the node connected to it, with no file on disk, and
wins over that input's texture file. The image is in the project working space,
so the Colorspace menu does not apply to it. An image that cannot be rendered
shows as magenta, and the node shows a warning that names it.

With Use Alpha on, the default, the alpha of the image on the Base Color input,
or on Emission Color when Base Color has none, is the surface's Geometry
Opacity: where it is transparent the surface shows what is behind it, as the
image would composited over it. The opacity is the Geometry Opacity control
multiplied by that alpha, so the default of 1 leaves the alpha unchanged. An
image connected to Geometry Opacity, or a texture file set on it, wins over the
alpha. With Use Alpha off the alpha is not read, and the Geometry Opacity
control is the opacity.

Cycles treats a base colour that carries an alpha as premultiplied, as though
its colour were already multiplied by that alpha.
MoonRay treats it as unpremultiplied, its colour not multiplied by that alpha.

## Preview surface

Beside the MaterialX surface the node authors a `PreviewSurface` shader, a
UsdPreviewSurface that is the material's universal surface. It is an
approximation for applications and renderers that read no MaterialX, and a
renderer that does read MaterialX uses the OpenPBR surface instead. Only part of
the material maps to it:

- Base Color, multiplied by Base Weight, sets `diffuseColor`.
- Base Metalness sets `metallic` and Specular Roughness sets `roughness`.
- Specular IOR sets `ior`.
- Coat Weight and Coat Roughness set `clearcoat` and `clearcoatRoughness`.
- Emission Color, multiplied by Emission Luminance, sets `emissiveColor`.
- Geometry Opacity sets `opacity`, with `opacityMode` set to `presence`: it is
  coverage, a cutout, not glass.
- Geometry Normal sets `normal`, only when it has a texture or an image input.

Textures and image inputs follow the mapped inputs into the preview. A colour
texture file carries its Colorspace menu choice onto the preview texture, which
reads it raw when the choice is the project's working space. The rest of
the material, among them transmission, subsurface, fuzz, thin film, anisotropy
and the coat's colour and normal, has no preview equivalent and is left out.

For layered, procedural or renderer-specific shading, use USDMaterialBuilder.
