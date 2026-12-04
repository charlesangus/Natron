# MaterialX

MaterialX materials render in a renderer once it has a translation backend; Cycles
and MoonRay get theirs in their own milestones, and a renderer without one is not
translated. A renderer with a backend is given its own native nodes: Natron
translates the material's MaterialX network when the renderer asks for it, and the
renderer never sees MaterialX. Storm is not translated. It
draws MaterialX through USD's own MaterialX support, as authored.

## Getting a MaterialX material in

- **Open a `.mtlx` file in USDRead.** The file becomes a scene with its materials
  under `/MaterialX`; see [USDRead](USDRead.md).
- **Reference it from a USD layer.** A `.usda` that references the `.mtlx` file
  composes the same materials, wherever the reference puts them.

Bind the material to geometry as for any other material (USDAssignMaterial).
Nothing about the translation is set on a node: a material that carries a
MaterialX network is translated for Cycles or MoonRay on its own.

## What is translated

The standard MaterialX nodes are mapped to the renderer's own. A node that
MaterialX implements as a nodegraph is expanded into its parts first, so a
nodedef from a library needs no mapping of its own as long as everything inside
it is mapped. Primvar names set on `geompropvalue` and `texcoord` nodes, and
input defaults, are kept. Nested nodegraphs are flattened; graph inputs become
the values they were set to.

A material is translated whole or not at all. Where a renderer takes a surface,
displacement or volume terminal, the matching MaterialX terminal feeds it; a
terminal the renderer cannot take makes the material untranslatable.

Translation is per material and on demand, so a scene costs in proportion to the
materials the renderer asks for. Editing one material re-translates that
material only. A translation is kept for its prim until that prim is dirtied,
added again or removed, so a scene that is re-added translates its materials again.

## Native networks win

A material that already has a network for the renderer, `outputs:cycles:surface`
for Cycles or `outputs:moonray:surface` for MoonRay, keeps it in that renderer:
the MaterialX network is ignored there. The same material still uses its
MaterialX network in a renderer that has no network of its own on it. A
material with no MaterialX network is never touched.

## Colour

- A colour constant that carries a colour space is converted into the project's
  OCIO working space. A constant with no colour space is taken to be in the
  working space already.
- A texture's colour space is not converted: it is passed to the renderer as its
  OCIO colour space name, and MaterialX names such as `srgb_texture` map to the
  project config's names.
- A colour space the project's OCIO config cannot resolve is an error naming
  it. The material falls back to magenta, as below. A project with no usable OCIO
  config resolves nothing, so every material that carries a colour space falls
  back the same way, with "no OCIO config" as the error.

## Magenta fallback

A material that cannot be translated renders flat, unlit magenta (1, 0, 1) in
place of a half-translated look. A material falls back when:

- it uses a node with no MaterialX nodedef, or with no mapping for the renderer;
- it uses a custom nodedef that has neither a nodegraph implementation nor a
  mapping;
- it has a colour space the OCIO config does not know.

The render shows a warning, one line per missing node:

```
<Renderer> cannot translate MaterialX node <nodedef> (<detail>) in materials: <material>, <material>
```

The detail is left out when there is none. A problem that belongs to no
single node, such as an unknown colour space, reads:

```
<Renderer> cannot translate the MaterialX networks (<detail>) of materials: <material>
```

Materials are listed by prim path. Fix the material and the line is gone at the
next sync.

## Approximations

Where a renderer only approximates a MaterialX input, the material still
renders as translated. If the input is set away from its MaterialX default, an
info note says so, once per input and not once per material:

```
<Renderer> only approximates input <input> of MaterialX node <nodedef> in materials: <material>
```

An approximated input left at its default produces no note. Notes are info,
never a warning, and do not make a material fall back.

## Custom libraries

The standard MaterialX libraries are loaded together with every library found
under the directories on USD's `PXR_MTLX_PLUGIN_SEARCH_PATHS`, once per process. Set the variable before
starting Natron. A custom nodedef implemented as a nodegraph in such a library
translates like a built-in node; one with no implementation and no mapping falls
back to magenta.

## Coverage

Which nodes each renderer translates is listed per renderer, as backends are
added.

### Cycles

Cycles materials are translated to Cycles shader nodes, built by the Cycles delegate
as they are. A material renders in the viewer's Cycles renderer and in USDRender
the same way.

**Translated**

- **Surfaces:** `standard_surface`, `open_pbr_surface`, `gltf_pbr`, `UsdPreviewSurface`
  and `disney_principled` map to Cycles' Principled BSDF. Other surface shaders are
  built from their parts (the closures below).
- **Closures:** the BSDF, EDF and VDF nodes the standard library defines that Cycles has a
  node for: diffuse (Burley, Oren-Nayar, translucent), dielectric, conductor, generalized
  Schlick, sheen, subsurface, layering, mixing and adding, scaling by a weight or colour,
  uniform emission, absorption and anisotropic volumes, and `surface`, `surface_unlit`,
  `volume` and `displacement`.
- **Maths and logic:** arithmetic, rounding, trigonometry, clamp and smoothstep, vector
  operations, 2D and 3D rotation, transforms by a constant matrix, comparisons, `switch`,
  and `and`, `or` and `not`.
- **Colour:** extract, combine, convert, mix, remap, luminance, RGB and HSV conversion,
  premultiply, the blend operators (burn, dodge, screen, difference, plus, minus, over,
  in, out, mask, matte, inside, outside) and `blackbody`.
- **Geometry and textures:** position, normal, tangent, bitangent, texcoord, view direction,
  `geompropvalue`, `geomcolor`, `image`, `normalmap`, `bump`,
  ramps and splits, `frame` and `time`.
- **Nodegraph implementations:** a node the library implements as a nodegraph is expanded
  into the nodes above, so the nodes of the standard library not listed under
  Not translated work wherever their parts do.

**True displacement.** A material with a displacement terminal gets the per-material
displacement method `true`, unless the material sets `cycles:displacement_method`
itself. On a subdivided mesh that moves the geometry; on a mesh that is not subdivided
Cycles has nothing to move, and the displacement only tilts the shading as a bump does. A
`displacement` node is a height about a midlevel of 0, as MaterialX has no midlevel.

**Not translated.** These nodes have no Cycles mapping, so a material using one falls back
to magenta (see Magenta fallback). The list is the one in
`Tests/fixtures/mtlx/coverage-cycles.json`.

- Cycles has no convolution in shaders: `ND_blur_color3`, `ND_blur_color4`, `ND_blur_float`, `ND_blur_vector2`, `ND_blur_vector3`, `ND_blur_vector4`, `ND_heighttonormal_vector3`.
- OSL-only closure; Cycles takes no OSL shader nodes from MaterialX: `ND_osl_set_ci`.
- Builds a material node; shader-typed values have no mapping and terminals are routed by the core: `ND_lama_surface`.
- Built on ND_layer_vdf: no Cycles node layers volume closures: `ND_lama_dielectric`, `ND_lama_generalized_schlick`.
- Light shaders are not material nodes; Hydra lights are separate prims: `ND_directional_light`, `ND_light`, `ND_point_light`, `ND_spot_light`.
- Matrices have no Cycles socket: `ND_add_matrix33`, `ND_add_matrix33FA`, `ND_add_matrix44`, `ND_add_matrix44FA`, `ND_creatematrix_vector3_matrix33`, `ND_creatematrix_vector3_matrix44`, `ND_creatematrix_vector4_matrix44`, `ND_determinant_matrix33`, `ND_determinant_matrix44`, `ND_divide_matrix33`, `ND_divide_matrix44`, `ND_dot_matrix33`, `ND_dot_matrix44`, `ND_extract_matrix33`, `ND_extract_matrix44`, `ND_ifequal_matrix33`, `ND_ifequal_matrix33B`, `ND_ifequal_matrix33I`, `ND_ifequal_matrix44`, `ND_ifequal_matrix44B`, `ND_ifequal_matrix44I`, `ND_ifgreater_matrix33`, `ND_ifgreater_matrix33I`, `ND_ifgreater_matrix44`, `ND_ifgreater_matrix44I`, `ND_ifgreatereq_matrix33`, `ND_ifgreatereq_matrix33I`, `ND_ifgreatereq_matrix44`, `ND_ifgreatereq_matrix44I`, `ND_invertmatrix_matrix33`, `ND_invertmatrix_matrix44`, `ND_multiply_matrix33`, `ND_multiply_matrix44`, `ND_subtract_matrix33`, `ND_subtract_matrix33FA`, `ND_subtract_matrix44`, `ND_subtract_matrix44FA`, `ND_switch_matrix33`, `ND_switch_matrix33I`, `ND_switch_matrix44`, `ND_switch_matrix44I`, `ND_transpose_matrix33`, `ND_transpose_matrix44`.
- No Cycles emission node takes a cone or measured distribution: `ND_conical_edf`, `ND_measured_edf`.
- No Cycles node layers volume closures: `ND_layer_vdf`.
- No Cycles node maps the Chiang and Deon hair models: `ND_chiang_hair_absorption_from_color`, `ND_chiang_hair_bsdf`, `ND_chiang_hair_roughness`, `ND_deon_hair_absorption_from_melanin`.
- Shader-typed values have no mapping; terminals are routed by the core: `ND_dot_lightshader`, `ND_surfacematerial`, `ND_volumematerial`.
- String and filename values have no Cycles socket: `ND_UsdPrimvarReader_filename`, `ND_UsdPrimvarReader_string`, `ND_constant_filename`, `ND_constant_string`, `ND_dot_filename`, `ND_dot_string`, `ND_geompropvalueuniform_filename`, `ND_geompropvalueuniform_string`.
- Procedurals, which come in a later milestone, M444 - Cycles MaterialX Procedurals: `ND_cellnoise2d_float`, `ND_cellnoise3d_float`, `ND_flake2d`, `ND_flake3d`, `ND_fractal2d_color3`, `ND_fractal2d_color3FA`, `ND_fractal2d_color4`, `ND_fractal2d_color4FA`, `ND_fractal2d_float`, `ND_fractal2d_vector2`, `ND_fractal2d_vector2FA`, `ND_fractal2d_vector3`, `ND_fractal2d_vector3FA`, `ND_fractal2d_vector4`, `ND_fractal2d_vector4FA`, `ND_fractal3d_color3`, `ND_fractal3d_color3FA`, `ND_fractal3d_color4`, `ND_fractal3d_color4FA`, `ND_fractal3d_float`, `ND_fractal3d_vector2`, `ND_fractal3d_vector2FA`, `ND_fractal3d_vector3`, `ND_fractal3d_vector3FA`, `ND_fractal3d_vector4`, `ND_fractal3d_vector4FA`, `ND_hextiledimage_color3`, `ND_hextiledimage_color4`, `ND_hextilednormalmap_vector3`, `ND_noise2d_color3`, `ND_noise2d_color3FA`, `ND_noise2d_color4`, `ND_noise2d_color4FA`, `ND_noise2d_float`, `ND_noise2d_vector2`, `ND_noise2d_vector2FA`, `ND_noise2d_vector3`, `ND_noise2d_vector3FA`, `ND_noise2d_vector4`, `ND_noise2d_vector4FA`, `ND_noise3d_color3`, `ND_noise3d_color3FA`, `ND_noise3d_color4`, `ND_noise3d_color4FA`, `ND_noise3d_float`, `ND_noise3d_vector2`, `ND_noise3d_vector2FA`, `ND_noise3d_vector3`, `ND_noise3d_vector3FA`, `ND_noise3d_vector4`, `ND_noise3d_vector4FA`, `ND_randomcolor_float`, `ND_randomcolor_integer`, `ND_randomfloat_float`, `ND_randomfloat_integer`, `ND_unifiednoise2d_float`, `ND_unifiednoise3d_float`, `ND_worleynoise2d_float`, `ND_worleynoise2d_vector2`, `ND_worleynoise2d_vector3`, `ND_worleynoise3d_float`, `ND_worleynoise3d_vector2`, `ND_worleynoise3d_vector3`.

**Differences that stay.** These differ from MaterialX in a translated material, and are known:

- `ND_blackbody`: Cycles' blackbody node is normalised, so the intensity is approximate.
- `splitlr` and `splittb`: MaterialX anti-aliases the split edge with a screen-space
  derivative. Cycles has no derivatives, so the edge is a hard step.
- `matte` on color4: differs by 0.034 in one channel at one pixel in the parity check,
  although it uses MaterialX's formula; the cause is not identified.

**Approximated inputs.** Every input below is read by Cycles' Principled BSDF in some
other way than the surface shader defines it. Set away from its default it gets the
approximation note (see Approximations).

- *standard_surface*: `transmission_color`, `subsurface_color` (Cycles tints with
  `base_color`, so it is mixed toward these by the weight); `transmission_depth`,
  `transmission_scatter`, `transmission_scatter_anisotropy` (no volume absorption or
  scattering in the Principled BSDF); `transmission_dispersion`,
  `transmission_extra_roughness`, `coat_anisotropy`, `coat_rotation` (dropped);
  `coat_affect_color`, `coat_affect_roughness` (Cycles darkens and saturates under the coat
  by its own model).
- *open_pbr_surface*: the transmission and subsurface colour, depth, scatter and dispersion
  inputs as for standard_surface; `specular_roughness_anisotropy` (a different stretch
  curve); `fuzz_weight`, `fuzz_color`, `fuzz_roughness` (modelled as sheen);
  `coat_roughness_anisotropy`, `coat_darkening` and `geometry_coat_tangent` (dropped);
  `thin_film_weight` (scales the thickness, which only approximates a partial film).
- *UsdPreviewSurface*: `useSpecularWorkflow` and `specularColor` (the workflow turns
  metallic off and the colour tints the IOR-derived reflectance instead of setting it);
  `opacityMode`, `displacement` and `occlusion` (dropped; displacement is a separate
  terminal and Cycles computes its own occlusion).
- *gltf_pbr*: `occlusion`, `thickness`, `attenuation_distance`, `attenuation_color` and
  `dispersion` (dropped); `iridescence` (scales the thin film thickness); `sheen_color`
  (glTF's sheen model differs).
- *disney_principled*: `clearcoat` (a different lobe), `clearcoatGloss` (one minus it),
  `subsurface` (a diffuse blend there, a scattering model in Cycles) and
  `subsurfaceDistance`.
- *standard_surface* and *open_pbr_surface*: `thin_walled` and `geometry_thin_walled` when
  driven per pixel.
- *image*: `layer` (Cycles reads the first layer), `framerange`, `frameoffset` and
  `frameendaction` (the file is read as one still frame).
- *burley_diffuse_bsdf*: `roughness` (Cycles' rough diffuse is Oren-Nayar).

A `thin_walled` input (`geometry_thin_walled` on open_pbr_surface) is a fixed switch in the
Principled BSDF. A constant, or a constant node, is honoured; a per-pixel value keeps the
default and gets the approximation note. The other control inputs of the surface shaders
(`useSpecularWorkflow`, `opacityThreshold`, `alpha_mode`, `alpha_cutoff`) may be connected.

The parity check over the translated nodes (`MtlxParityCyclesTest`) runs a curated sweep by
default. Set `NATRON_MTLX_PARITY_FULL=1` to run every variant; that takes about twice as long.

### MoonRay

Coverage is listed here as the MoonRay backend is added.
