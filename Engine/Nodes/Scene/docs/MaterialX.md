# MaterialX

Cycles and MoonRay translate MaterialX natively: Natron translates the material's
MaterialX network into the renderer's own nodes when the renderer asks for it, and
the renderer never sees MaterialX. A renderer without a translation backend is not
translated and gets the material as authored; Storm draws it through USD's own
MaterialX support.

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
  project config's names. Only colour-typed image nodes apply it: a float or vector
  `image` and `hextilednormalmap` read their file as raw data.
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
- **Procedurals:** `noise2d`, `noise3d`, `fractal2d`, `fractal3d`, `cellnoise2d`, `cellnoise3d`,
  `worleynoise2d`, `worleynoise3d`, `unifiednoise2d`, `unifiednoise3d`, `hextiledimage` and
  `hextilednormalmap`, every type variant including the float-amplitude ones, and `randomfloat`
  and `randomcolor`, the standard library's nodegraphs over cell noise. Cycles' own noise and
  Voronoi nodes use different algorithms, so these map onto `mx_*` nodes of the Cycles fork that
  follow MaterialX's noise arithmetic. An unconnected position is MaterialX's object-space
  position. The hex-tiled nodes read their file as `image` does, so `natron://` textures work.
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

- Cycles has no convolution in shaders: `ND_blur_color3`, `ND_blur_color4`, `ND_blur_float`, `ND_blur_vector2`, `ND_blur_vector3`, `ND_blur_vector4`.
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
- Flake procedurals have no Cycles node: `ND_flake2d`, `ND_flake3d`.

**Translated only in a pairing.** The `conditional` object of the same file lists a node that
translates only under a condition. `ND_heighttonormal_vector3` translates only when a
`normalmap` reads it (`ND_normalmap_float` or `ND_normalmap_vector2`); read by anything else, or
by a terminal, the material falls back. Cycles cannot sample a height's neighbours, so the pair
becomes one Bump node, and `ND_bump_vector3`, which is that pair, takes the same form:

- The Bump's distance is the product of `scale`, the normalmap's scale, 1/16 (the fixed factor
  of MaterialX's height to normal) and the world length of one UV unit. That length is measured
  at render time with two probe Bump nodes, one per UV axis, and shared by every Bump of the
  material with the same texcoord and normal. Stretched or skewed UVs get the geometric mean.
- Without UVs, or with constant ones, one world unit stands in for the UV unit.
- A connected `tangent` or `bitangent` is ignored: the Bump builds its frame from the surface.
  The Bump's own filtering stands in for MaterialX's Sobel filter, so a pairing carries an
  approximation note on the normalmap's `in`, and a `bump` one on its `height`.
- A vector2 normalmap reading it must have equal constant scales, while a float normalmap's scale may be connected; a height of constant value, or a scale
  of 0, gives the surface's normal.

**Differences that stay.** These differ from MaterialX in a translated material, and are known:

- `ND_blackbody`: Cycles' blackbody node is normalised, so the intensity is approximate.
- `splitlr` and `splittb`: MaterialX anti-aliases the split edge with a screen-space
  derivative. Cycles has no derivatives, so the edge is a hard step.
- `hextiledimage` and `hextilednormalmap`: MaterialX takes the screen-space derivative of the
  tiled coordinate for sampling; Cycles has no derivatives, so the incoming coordinate's
  derivatives are used. Filtering at tile borders can differ.
- `unifiednoise2d` and `unifiednoise3d`: the gamma stage of MaterialX's unified noise is omitted
  (a gamma of 1).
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

MoonRay materials are translated to MoonRay shaders and built by the MoonRay delegate in the
progressive viewer and in USDRender, the same way. A surface shader is mapped straight onto a
`DwaBaseMaterial`, input by input. A network of MaterialX closures (BSDFs, EDFs) is built from
MoonRay's own closure shaders, which keep the shape of the network; that needs a MoonRay install
that ships them, and without one such a material falls back (see Magenta fallback).

**Translated**

- **Surfaces:** `open_pbr_surface`, `standard_surface`, `UsdPreviewSurface`, `gltf_pbr`,
  `disney_principled` and `surface_unlit` map onto `DwaBaseMaterial`, as do the lama lobes it can
  express (diffuse, conductor, dielectric, subsurface, translucent, sheen and emission) combined by
  `surface`. An input the material cannot express is dropped or approximated, as listed below.
- **Closures:** `surface` over any closure network other than a single lama lobe becomes MoonRay's
  `ND_surface`, with its `bsdf` built from the closure shaders `oren_nayar_diffuse_bsdf`,
  `burley_diffuse_bsdf`, `translucent_bsdf`, `dielectric_bsdf`, `conductor_bsdf`,
  `generalized_schlick_bsdf`, `sheen_bsdf` and `subsurface_bsdf`, combined by `mix_bsdf`,
  `add_bsdf`, `layer_bsdf` and `multiply_bsdf` (float or colour weight). The lama combiners
  (`lama_mix_bsdf`, `lama_add_bsdf`, `lama_layer_bsdf`) are built from those. `mix_surfaceshader`
  mixes two surfaces of any kind, `OpenPBR` included, and `artistic_ior` becomes one map for each
  output that is read. Branches a constant weight or mix switches off are dropped before anything
  is mapped, so an unsupported closure behind a zero weight does not stop the material. A broken
  graph still does wherever it sits: a cycle, a connection to a missing node or a missing nodegraph
  output. A surface over a single lama lobe still becomes that lobe's `DwaBaseMaterial`.
- **Emission:** an EDF (`uniform_edf`, `mix_edf`, `add_edf`, `multiply_edf` with a float or a
  colour weight, and the lama equivalents) is carried as the colour it emits, so the same EDF drives a surface's
  `edf` and a volume's. A surface with an EDF and no BSDF translates.
- **Patterns:** every `ND_*` map shader MoonRay ships is passed through with its id unchanged, so
  the noise, maths, logic, colour, geometry and texture nodes follow MaterialX's definitions. The
  shipped shaders that cannot run as their node are left out (see Not translated), and `inside`
  and `outside` run each other's shader, since MoonRay's compute the reverse of MaterialX's.
  A node the library implements as a nodegraph is expanded into those, so the nodes of the
  standard library not listed under Not translated work wherever their parts do. Where MoonRay's
  shader computes something else than MaterialX's definition and the library has a nodegraph for
  the node, the nodegraph is used instead: `range`, `colorcorrect`, `trianglewave`,
  `tiledcircles`, `tiledhexagons`, and the color4 forms of the Adobe RGB and Display P3
  transforms.
- **Expansions:** MoonRay maps have one output, so `separate2`, `separate3` and `separate4` become
  one `extract` per connected output. `dot` nodes are removed and their links joined, and an
  unconnected `dot` becomes a constant of its type. Every `normalmap` runs as MoonRay's vector2
  `normalmap` with the y of its scale negated, since that shader's default bitangent is dPds × N,
  the mirror of MaterialX's N × dPds: a float scale s becomes (s, −s), a vector2 scale (x, y)
  becomes (x, −y), and a connected scale goes through a multiply by (1, −1). One feeding a
  surface's normal input reaches the material through an `RgbToNormalMap`, after that decoder,
  run at a scale of (1, −1), has turned the tangent-space colour into a render-space normal,
  which is what MoonRay's normal maps hand the material;
  on `open_pbr_surface`, one on `geometry_coat_normal` feeds the clearcoat's own normal.
  MoonRay's `switch` stops at `in5`, so a constant `which` that selects `in6` to `in10` has that
  input moved to `in1`. The worley `style` input is dropped at its default, the distance style,
  which is the only one MoonRay's worley noise has. Matrix values are passed in single precision,
  and `transformmatrix` of a vector3 by a matrix44 or a vector2 by a matrix33 runs MoonRay's
  vector4 or vector3 transform on the point (x, y, z, 1) or (x, y, 1), since its own forms drop the
  matrix's translation row,
  and the `amount` of `hsvadjust` on color4 and the inputs of `mix` on vector2 with a vector2 mix
  are widened to the width MoonRay's shaders declare.
  `rotate2d` and `rotate3d` get their `amount` negated, since MoonRay turns the other way;
  `cloverleaf` gets its `center` doubled, since MoonRay centres the leaves on half of it; and
  `ramptb`, `splittb` and `ramp4` get their top and bottom values swapped, since MoonRay puts the
  top ones at v = 0. A connected `amount` or `center` goes through a `multiply`.
  `texcoord` on vector2 goes through a `multiply` by (1, -1), since MoonRay's gives (u, -v); with
  no `multiply_vector2` shader installed it is not translated. `fract` becomes `in` minus
  `floor(in)`, as MoonRay has no shader for it. The color3 forms of `lin_adobergb_to_lin_rec709`,
  `adobergb_to_lin_rec709`, `lin_displayp3_to_lin_rec709` and `srgb_displayp3_to_lin_rec709`
  apply MaterialX's matrix as three `dotproduct` nodes, after MoonRay's own Adobe RGB or sRGB
  transfer function where the node has one, since MoonRay's shaders skip or transpose the matrix.
- **Displacement:** `displacement` with a float becomes a `NormalDisplacement`, its scale the
  height multiplier. With a vector it becomes a `VectorDisplacement` read in tangent, binormal,
  normal order; a connected scale on it cannot be translated, since its factor takes no connection.
- **Volume:** `volume` becomes a `BaseVolume`. `absorption_vdf` sets its attenuation colour and
  `anisotropic_vdf` its extinction, albedo and anisotropy; `uniform_edf` sets its emission, and
  `multiply` of a VDF or EDF by a float scales the attenuation or the emission. `anisotropic_vdf`
  needs constant absorption and scattering, since the albedo is the scattering over their sum.
  A volume material that cannot be translated falls back to a `BaseVolume` that glows magenta
  without scattering or attenuating, so the volume shows the fallback colour too.
- **Textures:** an `image` or `tiledimage` node reads a `natron://` live texture as it reads a
  file, and pointing it at another source re-renders the material.
- **Height to normal:** `heighttonormal` is computed by forward differences over shifted copies of
  the UV-driven part of the height, one texel apart, in place of MaterialX's Sobel filter, so a
  translated one carries an approximation note on its `in`. The step is read from the image header, and is
  1/2048 for a live, UDIM or unreadable image. The height must come from UVs, so a height built
  from position, from noise with no UV input or from a primvar that is not UV cannot be translated.
  It costs up to three times the height's texture reads. On indirect diffuse and glossy bounces
  the bump is noisier, since those use closest-texel lookups.

**Not translated.** These nodes have no MoonRay mapping, so a material using one falls back to
magenta (see Magenta fallback). The list is the one in
`Tests/fixtures/mtlx/coverage-moonray.json`.

- Build a material node; shader-typed values have no mapping and terminals are routed by the core: `ND_lama_surface`, `ND_surfacematerial`, `ND_volumematerial`.
- MoonRay has no volume closure shader that adds, mixes or colour-weights VDFs; a volume is one BaseVolume: `ND_add_vdf`, `ND_mix_vdf`, `ND_multiply_vdfC`.
- MoonRay has no ND_layer_vdf shader: `ND_layer_vdf`.
- An EDF translates as the colour it emits, which has no directional distribution to carry these: `ND_conical_edf`, `ND_generalized_schlick_edf`, `ND_measured_edf`.
- MoonRay has no hair closure, so neither the BSDF nor the helpers that only feed it translate: `ND_chiang_hair_absorption_from_color`, `ND_chiang_hair_bsdf`, `ND_chiang_hair_roughness`, `ND_deon_hair_absorption_from_melanin`.
- Convolution; MoonRay maps cannot sample their neighbours: `ND_blur_color3`, `ND_blur_color4`, `ND_blur_float`, `ND_blur_vector2`, `ND_blur_vector3`, `ND_blur_vector4`.
- DwaBaseMaterial's iridescence is an artistic hue ramp, not a thin film: `ND_lama_iridescence`.
- Its transmission layers a BSDF over an anisotropic_vdf interior, and MoonRay has no ND_layer_vdf shader: `ND_lama_generalized_schlick`.
- Flake procedurals have no MoonRay shader: `ND_flake2d`, `ND_flake3d`.
- The nodegraph needs ifequal on integers, which MoonRay has no shader for: `ND_standard_surface_to_gltf_pbr`.
- The nodegraph needs viewdirection, which MoonRay has no shader for: `ND_gooch_shade`.
- Light shaders are not material nodes; Hydra lights are separate prims: `ND_directional_light`, `ND_light`, `ND_point_light`, `ND_spot_light`.
- Matrices have no MoonRay shader attribute type: `ND_creatematrix_vector3_matrix33`, `ND_creatematrix_vector3_matrix44`, `ND_creatematrix_vector4_matrix44`, `ND_extract_matrix33`, `ND_extract_matrix44`, `ND_ifequal_matrix33`, `ND_ifequal_matrix33B`, `ND_ifequal_matrix33I`, `ND_ifequal_matrix44`, `ND_ifequal_matrix44B`, `ND_ifequal_matrix44I`, `ND_ifgreater_matrix33`, `ND_ifgreater_matrix33I`, `ND_ifgreater_matrix44`, `ND_ifgreater_matrix44I`, `ND_ifgreatereq_matrix33`, `ND_ifgreatereq_matrix33I`, `ND_ifgreatereq_matrix44`, `ND_ifgreatereq_matrix44I`, `ND_switch_matrix33`, `ND_switch_matrix33I`, `ND_switch_matrix44`, `ND_switch_matrix44I`.
- MoonRay has no shader that mixes displacement or volume materials: `ND_mix_displacementshader`, `ND_mix_volumeshader`.
- MoonRay has no integer or boolean map shader for these: `ND_add_integer`, `ND_convert_boolean_integer`, `ND_convert_integer_boolean`, `ND_ifequal_boolean`, `ND_ifequal_booleanB`, `ND_ifequal_booleanI`, `ND_ifequal_integer`, `ND_ifequal_integerB`, `ND_ifequal_integerI`, `ND_ifgreater_boolean`, `ND_ifgreater_booleanI`, `ND_ifgreater_integer`, `ND_ifgreater_integerI`, `ND_ifgreatereq_boolean`, `ND_ifgreatereq_booleanI`, `ND_ifgreatereq_integer`, `ND_ifgreatereq_integerI`, `ND_logical_and`, `ND_logical_not`, `ND_logical_or`, `ND_logical_xor`, `ND_subtract_integer`.
- MoonRay has no ND_blackbody shader: `ND_blackbody`.
- MoonRay has no ND_fractal2d shader, and its nodegraph needs one: `ND_fractal2d_color3`, `ND_fractal2d_color3FA`, `ND_fractal2d_color4`, `ND_fractal2d_color4FA`, `ND_fractal2d_float`, `ND_fractal2d_vector2`, `ND_fractal2d_vector2FA`, `ND_fractal2d_vector3`, `ND_fractal2d_vector3FA`, `ND_fractal2d_vector4`, `ND_fractal2d_vector4FA`.
- MoonRay has no ND_viewdirection shader: `ND_viewdirection_vector3`.
- MoonRay shader attributes take a string or a filename as a value, never from a connection: `ND_UsdPrimvarReader_filename`, `ND_UsdPrimvarReader_string`, `ND_constant_filename`, `ND_constant_string`, `ND_dot_filename`, `ND_dot_string`, `ND_geompropvalueuniform_filename`, `ND_geompropvalueuniform_string`.
- OSL-only closure; MoonRay takes no OSL shader nodes from MaterialX: `ND_osl_set_ci`.
- MoonRay's DSO for it does not load, as it references an attribute key it does not define: `ND_exp_vector4`, `ND_remap_color4`, and `ND_range_color4`, whose nodegraph needs `ND_remap_color4`.
- MoonRay's constant shader samples no boolean value, and mcrt crashes on it: `ND_constant_boolean`.
- MoonRay builds these as `mix_color3_color3`, so the fourth channel is lost: `ND_mix_color4_color4`, `ND_mix_vector4_vector4`.
- Worley noise in the solid cell style (`style` 1); MoonRay's worley noise has only the distance style: `worleynoise2d`, `worleynoise3d`, and `unifiednoise2d` and `unifiednoise3d` of the worley type.

A closure network that uses one of the nodes above falls back with a warning naming it.

**Approximated inputs.** Every input below is read by `DwaBaseMaterial` in some other way than
the surface shader defines it. Set away from its default it gets the approximation note (see
Approximations). Inputs a `DwaBaseMaterial` has no use for (normals, tangents) are dropped
without a note; a shading normal reaches it only through a `normalmap`, and a normal map's scale
other than 1, or a connected one, is approximate.

- *standard_surface*: `specular_color` (the metal's edge colour; dielectric reflection has no
  colour); `specular_anisotropy`, `coat_anisotropy`, `coat_rotation` (a different stretch curve;
  the clearcoat is isotropic); `transmission_depth`, `transmission_scatter`,
  `transmission_scatter_anisotropy` (refraction has no interior volume);
  `transmission_dispersion` (MoonRay's dispersion model differs); `subsurface` (scattering is
  full or none, so a partial weight shortens the radius); `subsurface_anisotropy` (isotropic);
  `sheen` (modelled as fuzz); `coat_color` (tints what lies under the coat); `coat_affect_color`,
  `coat_affect_roughness`; `thin_film_thickness` and `thin_film_IOR` (iridescence is a hue ramp,
  not a thin film).
- *open_pbr_surface*: the same set under OpenPBR's names (`specular_roughness_anisotropy`,
  `coat_roughness_anisotropy`, `transmission_dispersion_scale` and
  `transmission_dispersion_abbe_number`, `subsurface_weight`, `subsurface_scatter_anisotropy`),
  plus `coat_darkening` and `thin_film_weight`.
- *UsdPreviewSurface*: `useSpecularWorkflow` and `specularColor` (the workflow turns metallic off
  and the luminance of the colour becomes the reflectance; the colour is lost); `opacityMode`
  (presence always cuts out); `displacement` (a separate terminal) and `occlusion` (MoonRay
  computes its own).
- *gltf_pbr*: `occlusion`, `specular_color`, `thickness`, `attenuation_distance` and
  `attenuation_color` (dropped); `iridescence`, `iridescence_ior`, `iridescence_thickness` (no
  thin film); `sheen_color` (fuzz is shown at full weight unless the colour is black);
  `anisotropy_strength`; `dispersion`.
- *disney_principled*: `anisotropic`, `specularTint` (reflection has no colour), `sheen` (fuzz),
  `clearcoat` and `clearcoatGloss` (a different lobe; one minus it), `subsurface` and
  `subsurfaceDistance`.
- *closure shaders* (a network built from them, not the surfaces above): `normal` on any leaf
  other than a `normalmap` (dropped); on `dielectric_bsdf`, `conductor_bsdf` and
  `generalized_schlick_bsdf`, an anisotropic `roughness` (MoonRay's anisotropic reflection is
  always Beckmann, and its anisotropic transmission takes the mean of the two roughnesses);
  `retroreflective` and `thinfilm_thickness` on those three; `scatter_mode` T on a dielectric or
  Schlick (no `1 - F` on the transmission alone). Per closure:
  - `burley_diffuse_bsdf`: `roughness` (shaded as Oren-Nayar, so Burley's retro-reflection is lost).
  - `oren_nayar_diffuse_bsdf`: `energy_compensation`.
  - `dielectric_bsdf`: `tint` (MoonRay's reflection takes no colour, so the tint reaches
    transmitted light only, in every scatter mode).
  - `generalized_schlick_bsdf`: `color82`, `color90` and `exponent` (the reflectance is a Schlick
    curve from `color0` to white with exponent 5).
  - `sheen_bsdf`: `mode`.
  - `subsurface_bsdf`: `anisotropy` (the profile is isotropic).
  - `translucent_bsdf`: none.

  A dielectric on top of a layer with a connected base reflects only, since MoonRay shades the
  base as a branch of its own and a top that also transmitted would count that light twice.

  **Lobe limit.** MoonRay keeps at most 16 lobes at one hit and drops the later ones. A network
  whose branches can all shade at once past that count gives `bsdf` of `surface` the approximation
  note. Counted: a dielectric or Schlick lobe is 2 in `RT` scatter mode and 1 otherwise, a
  subsurface lobe is 0 (it lies outside the limit), a lama lobe is 2. The material still renders.
- *lama conductor*: `IOR` and `extinction` in scientific mode (the reflectance at normal
  incidence; the edge stays white), `anisotropy`. *lama dielectric*: `reflectionTint`,
  `anisotropy` and the interior volume inputs (`absorptionColor`, `absorptionRadius`,
  `scatterColor`, `scatterAnisotropy`). *lama diffuse* and *lama translucent*:
  `energyCompensation`. *lama sheen*: `roughness`. *lama subsurface*: `sssMode`, `sssIOR`,
  `sssAnisotropy`, `sssBleed`, `sssFollowTopology`, `sssSubset`, `sssContinuationRays`, `mode`
  and `albedoInversionMethod`; a connected `sssRadius` keeps the colour but loses its scale.
- *surface_unlit*: `transmission` and `transmission_color` (no transparency that does not refract).
- *multiply of a VDF or EDF*: a weight that is not a constant.
- *switch*: a connected `which`, while `in6` to `in10` are 0 and unconnected (MaterialX gives 0
  from `which` 5 on, MoonRay gives `in1`). With any of them set or connected the node is not
  translated.

The per-input tables are in `Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.cpp`; each row names the
`DwaBaseMaterial` attribute, the conversion and whether it is approximate.

**Differences that stay.** All of them, with the reason for each, are listed in
`Tests/fixtures/mtlx/parity-exceptions-moonray.json`. Among them: MoonRay's noise, cell noise, random and
worley shaders hash and place their features their own way, so the patterns differ everywhere;
`smoothstep` with `low` above `high` returns one minus the curve; `splitlr` and `splittb` step
hard where MaterialX anti-aliases the edge, which changes only the pixels along it.

The parity check over the translated nodes (`MtlxParityMoonRayTest`) runs one variant per node
family by default, and also every variant the backend expands where its family's pick is mapped
straight to its shader. Set `NATRON_MTLX_PARITY_FULL=1` to run every variant.
