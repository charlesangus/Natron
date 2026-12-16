# USDBakeTextures

Bakes the look of the materials bound to the meshes of its scene input into
UDIM texture files: each texel a mesh's UV layout covers takes the value its
material gives the point of the mesh it maps to. Each channel is baked to its
own set of half-float RGBA OpenEXR files (ZIP-compressed), one file per group,
channel, UDIM tile and frame. Like Write it is an output node: the Render
button, the render queue and `NatronRenderer -w` run it. A render bakes every
frame of the range in turn on the render thread, so the interface stays usable
while it runs. The node's output is its input, unchanged.

The materials are read as UsdPreviewSurface: constant inputs, image textures
read through a primvar reader (and optionally a 2D transform), live textures,
and USDProject3D projections, which give Diffuse Color their projected colour.

## Controls

- Filename (`filename`): the files to bake, such as
  `textures/<group>/<channel>.<UDIM>.####.exr`. A relative path is relative to
  the working directory. It must hold `<UDIM>` and end in `.exr`; a range of
  more than one frame also needs a frame token such as `####`. Missing folders
  are created and existing files are overwritten. See File names below.
- Prim Pattern (`primPattern`): a USD path expression naming the meshes to bake
  (`//*`, every mesh, by default). Prims it matches that are not meshes are
  ignored.
- Bake Grouping (`bakeGrouping`): which meshes bake into one UDIM texture set.
  Per Mesh (the default) gives each mesh its own set, so meshes that each use
  the same tiles do not overwrite each other; `<group>` is the mesh's path. Per
  Material bakes the meshes bound to one material into one set, and a mesh
  without a material into its own; `<group>` is the material's path, and where
  meshes of a set overlap in UV the later mesh in the scene wins.
- UV Primvar (`uvPrimvar`): the texture coordinate primvar laying out the tiles
  (`st` by default). Tile 1001 covers 0 to 1 in u and v, each tile further in u
  adds 1, and each row up in v adds 10.
- Resolution (`resolution`): the width and height, in texels, of every tile
  file (1024 by default).
- Padding (`padding`): how many rings of texels beyond the edges of the UV
  islands take the value of the nearest covered texel (4 by default), so a
  renderer filtering the texture near an island's edge does not blend in the
  empty texels around it. Each ring copies a neighbour from the ring within,
  edge neighbours before corner ones, without blending. Texels further out are
  zero.
- One toggle per material channel, each named after the UsdPreviewSurface input
  it bakes: Diffuse Color (`diffuseColor`, on by default), Emissive Color
  (`emissiveColor`), Specular Color (`specularColor`), Metallic (`metallic`),
  Roughness (`roughness`), Clearcoat (`clearcoat`), Clearcoat Roughness
  (`clearcoatRoughness`), Opacity (`opacity`) and Occlusion (`occlusion`, the
  material's own occlusion input), all off by default. A colour channel holds
  its colour with alpha 1; a scalar one holds its value in R, G and B with
  alpha 1. A channel other than Diffuse Color is baked only when a material
  bound to the baked meshes authors or connects its input.
- Ambient Occlusion (`ambientOcclusion`, off): bakes occlusion computed from the
  scene; see Ambient occlusion below.
- Occlusion Samples (`occlusionSamples`): the rays traced per texel (64 by
  default). More rays give less noise and take longer.
- Occlusion Distance (`occlusionDistance`): how far, in scene units, geometry
  blocks a ray (10 by default).
- Occlusion Scope (`occlusionScope`): what blocks the rays. Whole Scene (the
  default) is every mesh the scene draws, so nearby objects darken each other;
  Self is only the mesh being baked, so its map stays right wherever the mesh
  is placed.
- Normal (`normal`, off): bakes the normal the material shades with; see Normal
  maps below.
- Normal Space (`normalSpace`): the space Normal is written in, Tangent (the
  default), Object or World.
- Frame Range (`frameRange`): the frames to bake, each into files of its own:
  the project's range (the default), or Manual, First Frame (`firstFrame`) to
  Last Frame (`lastFrame`), which show only in Manual. Switching to Manual while
  both are 0 sets them to the project's range.

Occlusion Samples, Occlusion Distance and Occlusion Scope are greyed out while
Ambient Occlusion is off, and Normal Space while Normal is off.

## File names

Each file's name is Filename with its tokens replaced, the way
`MaterialBake::purposePath()` and `MaterialBake::groupPathPatterns()` build it:

- `<UDIM>` becomes the tile number, such as 1001.
- `<channel>` becomes the channel's name: `diffuseColor`, `roughness`,
  `ambientOcclusion`, `normal`, `objectNormal`, `worldNormal` and so on. A
  Filename without `<channel>` keeps Diffuse Color's files at the name as it
  is, and for any other channel inserts `_<channel>` before the `.` or `_` that
  precedes `<UDIM>`: `tex.<UDIM>.exr` gives `tex.1001.exr` for Diffuse Color
  and `tex_roughness.1001.exr` for Roughness. Where neither precedes `<UDIM>`,
  `_<channel>.` goes right before it.
- `<group>` becomes the group's prim path without its leading `/`, with `/`
  and every character but an ASCII letter, digit or `_` made `_`: `/World/Box`
  gives `World_Box`. Groups whose paths give the same name add `_2`, `_3` and
  so on in path order. A Filename without `<group>` keeps its name as it is
  when there is one group, and puts each group in a folder of that name,
  inserted before the file name, when there are more.
- A frame token such as `####` becomes the frame number.

So `textures/<group>/<channel>.<UDIM>.####.exr` bakes the roughness of
`/World/Box` at frame 1 to `textures/World_Box/roughness.1001.0001.exr`.

## Ambient occlusion

The ambient occlusion of a texel is the share of rays from its point on the
mesh that travel Occlusion Distance without hitting anything Occlusion Scope
names: 1 is fully open, 0 fully occluded. The rays leave the front of the face
(the side its normal points to), spread over the hemisphere around the face
normal with a cosine-weighted distribution, so rays near the normal count more
than grazing ones. Each starts a small distance off the face, scaled to the
size of the scene, so it does not hit the face it leaves. The ray directions
are a fixed pattern per texel, so a bake gives the same file every time. The
value is linear and written in R, G and B with alpha 1, to files named
`ambientOcclusion`.

## Normal maps

Normal bakes the material's normal input as a renderer shades with it: the
input, after its texture's scale and bias, is taken as a tangent-space vector
in the frame of the triangle's position derivatives along u and v about the
mesh's shading normal (its authored normals interpolated, or the face normal
without them), and turned into a world-space normal. That normal is then
written in Normal Space:

- Tangent: relative to the surface, in the MikkTSpace tangent frame computed
  from the mesh and the UV Primvar, with the bitangent's sign per vertex, the
  convention most texture tools and renderers read tangent-space maps in.
  Each component is encoded `n * 0.5 + 0.5`, so a normal along the surface
  normal is (0.5, 0.5, 1). Files are named `normal`.
- Object: the signed unit normal in the mesh's own space, components in -1 to
  1 (the files are half float, so negative values are kept). Files are named
  `objectNormal`.
- World: the signed unit normal in world space, as Object. Files are named
  `worldNormal`.

Alpha is 1.

A mesh whose material has no normal input bakes a flat map: the shading normal
itself, which is (0.5, 0.5, 1) everywhere in Tangent space, and the mesh's own
normals in Object and World space. The node warns, naming the mesh.

## Warnings and errors

The node warns, without stopping the bake, about matched meshes without the UV
Primvar and meshes inside instances (both skipped, by name), and about meshes
baked with a flat normal map. Each warning is given once per render.

The node sets an error, and the render fails before any file is written, when
Filename is empty, has no `<UDIM>`, does not end in `.exr`, or has no frame
token for a range of more than one frame; when no channel is on; or when Prim
Pattern does not parse. It also fails, before writing the frame's files, when
the input scene cannot be evaluated at a frame, when Prim Pattern matches no
mesh with the UV Primvar there, when the meshes' UV layouts cover no tile, or
when no material bound to the meshes gives a value to any chosen channel and
neither Ambient Occlusion nor Normal is on.

Cancelling the render stops the bake between and within meshes. Files already
written stay, and no error or warning is set.

Tolerance: none recorded.
