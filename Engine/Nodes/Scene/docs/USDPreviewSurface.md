# USDPreviewSurface

Authors a UsdPreviewSurface material, as a scene source with no scene input. The
material prim is at Prim Path, which follows the node's script name
(`/Material1` for a node named Material1) until it is set by hand. Under it the
node authors a `PreviewSurface` shader whose `surface` output is the material's
surface.

To use the material, connect the node to the Material input of a geometry node.
The geometry node places the material under its own prim (`/Card1/Material1`)
and binds itself to it with `material:binding`, which applies to the geometry's
descendants too unless they have their own. The material moves with the
geometry: under a USDXformPrim `/Transform1` the card binds
`/Transform1/Card1/Material1`. One material node feeding two geometry nodes gives
each its own copy.

Diffuse Color, Metallic, Roughness and Emissive Color set the shader's
`diffuseColor`, `metallic`, `roughness` and `emissiveColor` inputs. Colours are in
the project working space and are written unchanged: the node does no colour
conversion, and values outside 0 to 1 are kept. Animated knobs are written as
time samples.

The other knobs set the shader input of the same name: Use Specular Workflow and
Specular Color (`useSpecularWorkflow`, `specularColor`), Clearcoat and Clearcoat
Roughness, Opacity, Opacity Mode, Opacity Threshold, IOR, Occlusion and
Displacement, all at the UsdPreviewSurface defaults. Metallic 1 with Roughness 0
is a mirror. Opacity below 1 in the Transparent mode is glass: it reflects by
its IOR and, in a renderer that traces rays, refracts what is behind it; IOR 1
lets it through unbent. In the Presence mode the missing opacity is a hole, with
no refraction. Above 0, Opacity Threshold cuts the surface out wherever its
opacity is below the threshold.

Each input has a texture file knob, such as Displacement Texture for
Displacement. A texture that is set replaces the input's value with a
`UsdUVTexture` shader named after the input (`diffuseColorTexture`, for
example), read at the bound prims' `st` primvar through one shared
`UsdPrimvarReader_float2` named `TexCoordReader`. Colour textures feed the input
from their `rgb` output; Metallic, Roughness and Displacement textures feed it from `r` and
are read as raw values. The file path is authored as written, even when it does
not resolve; the node then sets a warning that names each such path, and the
renderer draws the surface without that texture. The Displacement Texture moves
geometry rather than shading it, and in Natron Utility only on diced meshes:
see the Displacement section of USDRender.

The node has six optional image inputs: Diffuse Color, Roughness, Metallic,
Normal, Emissive Color and Displacement. A connected input drives the shader input of the same
name live from the image of the node connected to it, with no file on disk, and
wins over that input's texture file. Its `UsdUVTexture` reads the file
`natron://<node>/rgba?v=<hash>`, where node is the connected node's fully
qualified name and hash identifies its image. An image that does not change over
time has one path, written as the default. One that does gets a path per project
frame, written as time samples, each with its own hash. Diffuse Color and
Emissive Color read `rgb` with the colour space left to the renderer; Roughness,
Metallic and Displacement read `r` as raw values. Normal takes a tangent-space normal map encoded
in 0 to 1. It is read as raw `rgb` with a scale of 2 and a bias of -1, and drives
the shader's `normal`, which the node writes only when the input is connected.

An input whose image declares UDIM tiles in its `natron/udimTiles` metadata (for
example `1001-1004,1011`, set with MetadataModify as a string) reads the set
instead: the file is `natron://<node>/rgba.<UDIM>?v=<hash>`, which USD and Storm
resolve to one texture per tile, each rendered from the image under that tile.
The texture coordinates reach the texture unchanged, with no `UsdTransform2d`,
because the integer part of the UVs picks the tile. Changing the set of tiles
gives the set a new path; an image that changes over time can declare other
tiles at each frame, and is a set when it declares tiles at any frame of the
project's range. A frame at which it declares none, or whose declaration does not
parse, shows nothing, and the node warns, naming those frames. Tiles above 1100 are rendered but never read, and the node
warns about them. A tile that cannot be rendered shows magenta, with a warning. Storm
sizes a whole set from its lowest tile, so the tiles should share a size; the
others are resampled to it. When no frame declares tiles, a declaration that does
not parse is ignored, the input is read as a single texture, and the node warns,
naming the input. A
texture file path containing `<UDIM>` is checked for warnings by resolving its
tiles.

With Use Alpha on, the default, the alpha of the image on the Diffuse Color
input, or on Emissive Color when Diffuse Color has none, drives the shader's
`opacity` from its texture's `a` output, with `opacityMode` set to `presence`.
Where the image is transparent the surface shows what is behind it, at the ratio
of the alpha, as the image composited over it; the emission and the specular
fade with it. Live textures are served with their colour divided by their alpha,
as USD expects of a texture, and the renderer multiplies it back. Where the
alpha is 0, up to 8 pixels from pixels with an alpha, the colour is that of the
nearest of them, so the texture's filtering blends no black into soft edges;
farther out it is left as rendered. A surface with
an opacity is drawn in Storm's translucent pass, which writes no depth or prim
id. With Use Alpha off, the Opacity knob is the opacity.

The material only names the images. The viewer and USDRender render them before
they draw a frame, and USD reads them through Natron's `natron` asset resolver. An
image is always rendered in the project's first view, whichever view is drawn.
Changing the connected image re-writes this node's material and no other layer.
An image that cannot be rendered shows as magenta, and the
node shows a warning that names it. That includes an input whose node was deleted,
until something is connected to the input or the deletion is undone. Disconnecting
an input is not a deletion: the material goes back to its own colour.

The surface is lit only by the scene's lights, and by a renderer's headlight when
one is turned on: with neither, only Emissive Color shows. For an unlit image on a
card or a projection, use USDEmissiveMaterial.

MaterialX is not supported.

Tolerance: none recorded.

The material's `outputs:displacement` is connected to the shader's displacement
output only when Displacement is non-zero or animated, or a Displacement Texture
file or Displacement image input is set, even one that does not resolve. At zero
with no texture the node authors no displacement output, so renderers that
honour it are unaffected by default.
