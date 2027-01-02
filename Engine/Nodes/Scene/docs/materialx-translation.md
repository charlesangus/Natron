# MaterialX translation: spike findings and design

This note records what M439 - MaterialX Translation Spike measured, and the design that M440 - MaterialX
Translation Core through M445 build on. It covers OpenUSD 26.08 and MaterialX 1.39.5, on Linux x86-64.

## Evidence

Measured with throwaway tooling on branch `milestone/m439-materialx-translation-spike` (not merged): a logging scene index `Engine/Nodes/Scene/MtlxSpikeFilter.cpp` and the fixtures and scripts in `tools/mtlx-spike/`. Case names below (`<fixture>_<mode>_<renderer>`) are that branch's batch cases, run on an NVIDIA GPU with a real X display and again on llvmpipe.

Fixtures:

- `mtlx_spike.usda`, USD-authored, at `/World/Looks`:
  - `OpenPbr`: `ND_open_pbr_surface_surfaceshader`. `base_color` comes from `ND_image_color3` (file `colorSpace = "srgb_texture"`). `specular_color` comes from a nodegraph `Graph`: position(object) × the graph input `scale` = 4, into `noise3d_color3`.
  - `Standard`: `ND_standard_surface_surfaceshader`, with `base_color` from `ND_checkerboard_color3`.
- `mtlx_ref.usda` references `mtlx_spike.mtlx` (the same OpenPbr material, document `colorspace="lin_rec709"`) through usdMtlx, at `/MaterialX`.

Modes:

- `off`: the spike index is disabled.
- `registry`: the spike index is registered with `HdSceneIndexPluginRegistry`.
- `engine`: an attempted insertion into `UsdImagingGLEngine`.
- `both`: `registry` plus `engine`.
- `remap`: `registry`, plus serving the `mtlx` network under the `cycles` and `moonray` contexts.

All 30 batch cases (2 fixtures × 5 modes × 3 renderers) exited 0 within 3–24 s.

## 1. Does a registry filter run for every renderer, in USDRender and the viewer?

**Answer: yes, for Cycles and MoonRay, in batch USDRender and in the GUI viewer. Storm consumes `mtlx` as authored and is out of the translation work. Confidence: high.**

Batch evidence, from cases `mtlx_spike_registry_{cycles,moonray,storm}`:

- `registry_callback_fired` and `filter_created` appear once per engine, with `renderInstanceId` `UsdImagingGLEngine_Cycles_0x…`.
- `engine_built` has `usesUsdImagingSceneIndex: true` in every case, so 26.08 takes the scene-index path and the registry callback is always reached.

GUI evidence, from the `mtlx_spike_registry` GUI case:

- The callback fires for `GL` at about 4 s. It fires for `Cycles` (about 246 s) and `Moonray` (about 248 s) when the script switches the renderer.
- `material`, `network`, `node` and `context_get` events follow for each renderer.
- Storm in the GUI logs no `context_get`. Storm needs no translation (section 7), so its viewer sync does not matter for this design; that viewer also drew no geometry (see section 7).

The engine insertion point does not exist. In 26.08, `UsdImagingGLEngine` keeps the merging scene index and the terminal scene index private, and its chain builder is not virtual. Every `engine` case logs `engine_insert_unavailable`.

Not verified:

- The edge case where the callback never fires; it did not occur.
- A build without usdMtlx or hdMtlx.

### Registration recommendation

At startup, beside `registerLiveTextures`, call `HdSceneIndexPluginRegistry::RegisterSceneIndexForRenderer` once per renderer display name, with:

- display names `"Cycles"` and `"Moonray"` (the names those delegates report); the spike also registered `"GL"`, only to observe Storm;
- insertion phase 0;
- `InsertionOrderAtStart`.

The callback receives the input scene and the `renderInstanceId`. It builds the scene index and binds the backend from the display name.

### Mechanism: not an `HdMaterialFilteringSceneIndexBase`

The remap that section 3 shows working was done by the spike's `ContextProbe`, a pass-through `HdSingleInputFilteringSceneIndexBase` in front of the `HdMaterialFilteringSceneIndexBase` subclass. `ContextProbe` wraps each material prim's `material` container: `GetNames()` adds `cycles`/`moonray` when `mtlx` is present, and `Get(cycles)` returns the `mtlx` network. The filtering function only logged.

A bare `HdMaterialFilteringSceneIndexBase` cannot do this in 26.08:

- its material container's `Get(name)` calls the input's `Get(name)` and runs the filtering function only when a container comes back; for a context the input lacks it returns null without calling the function, and `GetNames()` is the input's unchanged;
- the function receives one `HdMaterialNetworkInterface` for the requested context, so it can neither read `mtlx` while serving `cycles` nor see whether a sibling context exists;
- `GetPrim`, `GetChildPrimPaths` and `_PrimsAdded/_Removed/_Dirtied` are `final`, so none of this can be added in a subclass.

M440's index is therefore an `HdSingleInputFilteringSceneIndexBase` that wraps the `material` container itself, as `ContextProbe` did, and translates where `ContextProbe` copied. It can still use `HdDataSourceMaterialNetworkInterface(primPath, mtlxNetwork, primContainer)` internally to read the `mtlx` network and build the result (`Finish()`).

## 2. Network shape handed to the filter

**Answer: one flattened network per render context. Node names are paths relative to the material. Confidence: high (dumped from both sources).**

UsdImaging presents two containers to the filter:

- `mtlx`, whose terminal is `surface`;
- `__all`, whose terminal is `mtlx:surface`.

Each network has the keys `nodes`, `terminals`, `interface` and `config`. Both `interface` and `config` are empty.

Each node has:

- `nodeIdentifier`, an `ND_*` id;
- `parameters`, with a typed `value`, a `typeName` and, when authored, a `colorSpace`;
- `inputConnections`, as lists of `{upstreamNodePath, upstreamNodeOutputName}`.

`renderContextNodeIdentifiers` and `nodeTypeInfo` are null.

Nodegraphs are flattened: there is no node for the graph itself, and graph interface inputs are resolved into values. For example, the graph input `scale` = 4 arrives as `Graph/Scaled.in2 = 4`.

USD-authored OpenPbr, `mtlx` context (case `mtlx_spike_registry_storm`):

```
terminal surface -> Surface.out
Surface        ND_open_pbr_surface_surfaceshader  base_weight=1 specular_roughness=0.35
               base_color <- Image.out, specular_color <- Graph/Noise.out
Image          ND_image_color3      file=@./moonray-texture.png@ (colorSpace srgb_texture) u/vaddressmode=periodic
Graph/Noise    ND_noise3d_color3    amplitude=(0.5,0.5,0.5) pivot=0.5   position <- Graph/Scaled.out
Graph/Scaled   ND_multiply_vector3FA in2=4                              in1 <- Graph/Position.out
Graph/Position ND_position_vector3  space=object
```

Standard has 2 nodes: `Surface` (`ND_standard_surface_surfaceshader`, base=1, metalness=0, specular_roughness=0.3) and `Checker` (`ND_checkerboard_color3`, colours and `uvtiling=(8,8)`).

usdMtlx OpenPbr, `mtlx` context (case `mtlx_ref_registry_storm`):

```
terminal surface -> Surface.surface        (output named "surface", not "out")
Surface          ND_open_pbr_surface_surfaceshader  base_weight=1 specular_roughness=0.35
NodeGraphs/Image ND_image_color3   file=@moonray-texture.png@ (colorSpace srgb_texture)
Graph/Noise, Graph/Scaled, Graph/Position   as above
```

Rules for the translator:

- Walk from the terminal of one context. Never iterate the whole node map.
- Accept any terminal output name.
- Resolve `file` against the layer that authored it. With usdMtlx, the path is relative to the `.mtlx` file.

Parameter value types in the dump are `GfVec3f`, `float`, `SdfAssetPath` and `string`.

### `__all` has 8 nodes, `mtlx` has 5

**Answer: the difference is caused by an unreached duplicate of the nodegraph, which usdMtlx authors under the material. Confidence: high (composed stage inspected).**

The composed stage of `mtlx_ref.usda` (`Usd.PrimRange`) has these shader prims under `/MaterialX/Materials/OpenPbr`:

- `Surface`;
- `NodeGraphs/Image`;
- `NodeGraphs/Graph/{Position,Scaled,Noise}`;
- `Graph/{Position,Scaled,Noise}`.

`Surface.specular_color` connects to `Graph/Noise`, so the `NodeGraphs/Graph/*` copy is never reached.

- The `mtlx` network is built from the `mtlx:surface` output, which gives 5 nodes.
- The `__all` network collects every shader under the material, which gives 8 nodes.

USD-authored materials have no such copy, so both contexts have 5 nodes. This is a second reason to walk from the terminal.

## 3. Context handling: remap in the scene index, or forks that ask for `mtlx`

**Answer: remap in the scene index (synthesize the delegate's context from `mtlx`, then translate). No change to the Cycles or MoonRay fork is needed. Confidence: high.**

What each delegate requests (`engine_built.materialRenderContexts`, and the order of `context_get`):

| Delegate | Contexts requested |
| --- | --- |
| Cycles | `cycles`, then `''` |
| MoonRay | `moonray`, then `''` |
| Storm | `glslfx`, `mtlx` |

Without remapping (case `mtlx_spike_registry_cycles`), every request returns `presentInInput false, returned false`.

- Cycles logs "Cycles finds no surface or volume for its render contexts" and renders the fallback grey: spheres around 0.14–0.20 on a 0.25 background.
- MoonRay renders 0.13 grey.

With `remap` (cases `mtlx_spike_remap_{cycles,moonray}`), where `ContextProbe` served `mtlx` under the delegate's context:

- `context_get` reports `remapped true, returned true`.
- `interface_network` shows the network under `cycles` or `moonray`, with terminal `surface`.
- The delegates consume it, and fail only because the ids are untranslated `ND_*`:
  - **hdCycles** logs "Could not create node '/Surface'" and "Invalid prim name 'Graph/Noise'", then "Could not find terminal node '/Surface'". Both spheres vanish: every pixel equals the 0.25 background. hdCycles creates nodes as `AbsoluteRoot.AppendChild(name)`, so **translated node names must be single prim-name tokens**. Use `Graph_Noise`, not `Graph/Noise`.
  - **hdMoonray** logs "Couldn't find DSO for 'ND_image_color3'" and similar for every node, including `/World/Looks/OpenPbr/Graph/Position`, so nested names do not trouble it. It renders error purple (0.215, 0.043, 0.249).

Design for M440:

- The index adds the delegate's own context (`cycles` or `moonray`) to the material's names when `mtlx` is present, and serves it by translating the `mtlx` network.
- Native wins: if the input already holds the delegate's own context, the index passes the material through untouched.
- The universal `''` context (e.g. UsdPreviewSurface), which hdCycles and hdMoonray request after their own, does not count as native: a material with `''` and `mtlx` is still translated, and the delegate takes its own context first.
- Storm keeps `mtlx` untouched.

## 4. Colour-space metadata

**Answer: a per-parameter `colorSpace` reaches the filter. The document-level colour space does not. Confidence: medium-high.**

The `file` parameter of the image node carries `colorSpace: srgb_texture` in both sources and in every context, including the remapped ones (case `mtlx_ref_registry_cycles`). All other parameters have an empty `colorSpace`.

The `.mtlx` document's `colorspace="lin_rec709"` does not appear anywhere in the network, and neither does the `__usdPrimInfo` data that the filter sees.

Recommendation for `MtlxColour`:

- resolve a value's space as M440's chain does (the input's own, else its nodegraph's, else the document's). The filter sees only what usdMtlx folds into the input's `colorSpace`, and the document space does not reach it (above), so an empty `colorSpace` at the filter means the project working-space default (`lin_rec709` in MaterialX terms, mapped onto the working space); a nodegraph-level space is untested here and M440 must cover it;
- map MaterialX names (`srgb_texture`, `lin_rec709`, `acescg`, …) onto the OCIO working space;
- for `color3` constants with a non-empty `colorSpace`, convert the value at translation time;
- for textures, pass the space to the delegate's texture node.

Not verified:

- A `colorSpace` authored on a `color3` constant input.
- A `.mtlx` document with a non-default `colorspace`. The unverified assumption is that usdMtlx folds it into each input's `colorSpace` (in this run every input was either explicit or default).

## 5. Inlining and the atomic set

**Answer: 540 atomic nodedefs (137 distinct categories) after recursive nodegraph inlining of the 807 nodedefs that ship in the bundle. Confidence: high.**

Run: `tools/mtlx-spike/atomic_set.py <AppDir>/lib/usd/usdMtlx/resources`, with pip MaterialX 1.39.5.

- 266 of the 807 nodedefs are nodegraphs.
- 540 nodedefs are atomic, implemented per shading target. By target: genglsl 529, genosl 529, genmdl 539, genmsl 45, genslang 37.
- `ND_volumematerial` has no implementation.

| Shader | Atomic nodedefs after inlining | Breakdown |
| --- | --- | --- |
| standard_surface | 33 | pbr 16, math 10, channel 3, compositing 2, adjustment 1, conditional 1 |
| open_pbr_surface | 45 | math 18, pbr 16 (incl. `anisotropic_vdf`, `layer_vdf`), channel 6, conditional 3, compositing 2 |
| UsdPreviewSurface | 25 | pbr 10, math 8 (incl. `normalmap_float`), conditional 3, channel 2, compositing 2 |
| checkerboard_color3 | 6 | `mix_color3`, `dotproduct_vector2`, `floor_vector2`, `modulo_float`, `multiply_vector2`, `subtract_vector2` |
| gltf_pbr | 32 | |

Library groups (atomic nodedefs/categories). The category counts sum to 140 because `add`, `multiply` (math and pbr) and `mix` (compositing and pbr) appear in two groups:

- math 230/41
- conditional 73/6
- compositing 46/17
- pbr 41/30
- procedural2d 37/9 (`cellnoise2d flake2d fractal2d noise2d ramplr ramptb splitlr splittb worleynoise2d`)
- geometric 19/8
- adjustment 18/5
- channel 17/5
- organization 16/1 (`dot`)
- procedural3d 13/5
- procedural 12/1 (`constant`)
- texture2d 8/2 (`image`, `hextiledimage`)
- light 3/3
- application 2/2 (`frame`, `time`)
- convolution2d 1/1 (`heighttonormal`)
- one each of `surface_unlit`, `surfacematerial`, `osl_set_ci`, and npr `viewdirection`

Findings that change backend plans:

- **`ND_blur_*` is a nodegraph whose body is only `constant`.** Inlining therefore turns blur into an identity pass-through without any error. To keep blur "unsupported" (M442 and M443), the backend must reject it by category before inlining.
- **`fractal2d` is atomic.** It cannot be inlined, so M442 needs a mapping for it or must mark it unsupported.
- **`separate2/3/4` inline to `extract`.** The planned expansion of separateN into extract in M442 is already done by inlining.
- `tiledimage` inlines to `image` plus vector2 math. `colorcorrect`, `disney_principled` and `unifiednoise2d` are nodegraphs. `unifiednoise2d` reaches `noise2d`, `cellnoise2d`, `worleynoise2d` and `fractal3d`.

Inlining rule for `MtlxTranslator`:

- If the backend maps a nodedef directly, emit it.
- Otherwise, if the nodedef is a nodegraph, inline it recursively, prefixing the inner node names with the outer name and joining with `_`.
- Node names are flattened the same way (`Graph/Noise` → `Graph_Noise`). If a flattened name collides with a name already emitted, append `_2`, `_3`, … until it is unique; connections follow the renamed node.
- Otherwise the node is unsupported, and the whole material falls back.

Inlining needs the nodedef library. The network carries only ids.

## 6. Reference evaluator (T4)

**Answer: MaterialX's GLSL renderer. OSL `testshade` is not obtainable. Confidence: high.**

OSL:

- `oslc` and `testshade` are absent from the bundle and from natron-dev.
- Ubuntu 22.04 has no `openshadinglanguage` package.
- Generating OSL source works, but nothing can run it.

GLSL route (`tools/mtlx-spike/t4_noise.py`, via `t4-probe.sh`):

- Graph: `position(object) × 8 → noise3d_float(amplitude 1, pivot 0)`.
- Rendered with `MaterialXRenderGlsl.GlslRenderer` at 64×64, FLOAT, using `renderTextureSpace`, and read back to EXR, channel Y.
- Range −0.7027…0.6587 on both the NVIDIA GPU and llvmpipe. Largest absolute difference between them 1.18e-6; image mean −0.00668.
- Render time about 1 s. Installing pip MaterialX takes 8–11 s.

Caveat: texture-space rendering maps object-space position onto the screen quad. Parity cases must sample the same domain in Natron, a quad or a camera-facing card, or feed `texcoord` instead.

How the M440 harness calls it:

- `MtlxParity` links the bundled `libMaterialXRenderGlsl.so.1` (the AppImage has no MaterialX Python module).
- It builds a one-node document per case, renders it with `GlslRenderer::renderTextureSpace` under the existing GL test runner (Xvfb, llvmpipe), and compares against the delegate's render of the translated node.
- Tolerance is about 1e-5 for the reference across GPUs, plus whatever the backend's own sampling noise needs.
- For local probing, `t4_noise.py` stays as a Python fallback using pip MaterialX.

## 7. Storm and MaterialX

**Answer: Storm needs no translation. Confidence: high for the context handling, not applicable to appearance.**

Storm consumes the `mtlx` context as authored, and no translation is applied to it. Storm's MaterialX rendering is hdSt's own support (user-confirmed), not something this design adds.

What is established:

- Filter dumps show Storm requests `mtlx` and receives both full networks (section 2).
- The environment probe finds:
  - hdMtlx linked;
  - 807 nodedefs, including `ND_open_pbr_surface_surfaceshader` and `gltf_pbr`;
  - Sdr reports `open_pbr_surface`, `standard_surface`, `image_color3` and `noise3d_color3` with source type `mtlx`.

Why the spike has no Storm appearance result. These are harness limits, not MaterialX results:

- Batch Storm images are black in every mode, including with the filter off. The headless GL context that USDRender creates for Storm is below 4.5 ("HgiGL minimum OpenGL requirements not met").
- The GUI script waited on a convergence Storm never reports (`RefineConverged False`), and its viewer had no framed geometry.

A Storm look check belongs with M445 - USDOpenPBR Node's own UAT.

## 8. UDIM files

A texture file whose path holds `<UDIM>` names a set of tiles on disk, one per 1x1 square of texture space: tile 1001 covers u and v from 0 to 1, 1002 the square to its right, and 1011 the one above 1001. `UdimFileTiles` lists the tiles of such a path, resolving each tile's file. A set need not fill every tile: one covering 1001-1002 and 1011-1012 is as valid as one covering 1001-1004. Each delegate then lays the tiles out in its own way, in the live-texture filter (`LiveTextureSceneIndex`), which runs on the network after the MaterialX translation.

**Relative paths.** A relative path is anchored as USD anchors an asset path: to the layer that authors it, or with no layer to the working directory, where the asset resolver looks for an unanchored path.

**Listing cost.** Hydra filters a material again on every read of its network, so each filter keeps the tiles it listed for a path and lists them again only once the directory holding the tile files has changed, and while that directory's time is too recent to tell. A new tile inside a directory named by the token is seen once the material is removed. Each warning about a set is posted once, until what it says changes or its material goes.

**Cycles.** Cycles loads only the tiles an image node lists, and hdCycles lists none for a file on disk. The filter sets the `tiles` parameter of every `cycles_image_texture` with a UDIM file to the tiles on disk, and that covers MaterialX `image` and `tiledimage` nodes, which the Cycles backend expands into `image_texture`. The expansion keeps the `<UDIM>` token and resolves the path through its tiles (`UsdShadeUdimUtils::ResolveUdimPath`). A UDIM file with no tile on disk still becomes an image node rather than the node's `default` input, so that the filter can give it the missing colour.

**Storm.** Storm binds a UDIM file as a texture array, which the shader MaterialX generates for an image node samples as one texture, so that material would not compile. The filter expands each MaterialX UDIM image into one image node per tile, with the texture coordinates moved into that tile's square, and a chain of `ifequal` nodes keeps the tile the coordinates fall in. Each tile takes a texture unit, and a material has what the GPU gives a fragment shader (`GL_MAX_TEXTURE_IMAGE_UNITS`, read when Storm's GL context is set up, 16 until then) less the five Storm keeps. A material whose tiles would need more than that gets the missing colour and a warning. `UsdUVTexture` UDIM files go to Storm as authored, since Storm finds their tiles itself. A live `natron://` UDIM set read by a MaterialX image node is not expanded, so Storm cannot sample it.

**MoonRay.** The MaterialX image shaders (`ND_image_*`, `ND_tiledimage_*` in materialx_shaders) see `<UDIM>` in their `file` input and read it through MoonRay's `UdimTexture`, but only in scalar mode: their vectorized shader returns the fatal colour for every UDIM file, and MoonRay picks vectorized by default. The filter therefore expands each MaterialX UDIM image per tile as it does for Storm, with MoonRay's own shaders for the nodes it adds. MoonRay's `ND_texcoord_vector2` returns v negated, so the coordinates it reads for an image with no `texcoord` connection are flipped back. The end of the `ifequal` chain is the image's `default` input, black unless authored, so that gaps and coordinates outside the set read as an image node with no file does. A `UsdUVTexture` or `ImageMap` UDIM file goes to MoonRay's image map as authored, which reads the tiles itself; an `ImageMap` is set to give its `default_color`, black unless authored, where it finds no tile.

**Missing tiles.**

| Case | Cycles | Storm | MoonRay |
|---|---|---|---|
| Gap between tiles | magenta (Cycles' kernel draws a tile it was not given in its missing-image colour), no warning | black (sampled as zero), no warning | the image's `default` input, black unless authored, no warning |
| No tile on disk at all | whole texture magenta, warning | whole texture magenta, warning | whole texture magenta, warning |

A gap is not an error, so it is not warned of: geometry laid out on a sparse set has no texture coordinates there. Only a set with no tile on disk at all, or a live tile that failed to render, shows the missing colour with a warning.

**Reloading.** Each renderer keeps the textures it has loaded by their paths. The reload button of a file knob records a reload of its path (`FileStampRegistry::noteReload`): the live-texture filter then lists the set's tiles again and names each reloaded file by another spelling of the same path, one per reload (`dir/./file`, `dir//./file`, ...), and the renderers that are already running have the materials reading it dirtied, so each reads the file again as if its path had changed.

## Bundle and search paths

The bundle provides:

- `lib/usd/usdMtlx/resources/libraries` (stdlib, pbrlib, bxdf; also cmlib, lights, mdl, nprlib, targets);
- `libMaterialX{Core,Format,GenShader,GenGlsl,GenHw,Render,RenderHw,RenderGlsl}.so.1`;
- `libusd_usdMtlx` and `libusd_hdMtlx`;
- the `_usdMtlx` module.

The usdMtlx plugin is registered for file format `mtlx`.

`HdMtlxSearchPaths` lists two paths:

- a conan path from the build machine (`/opt/conan_home/…/share/MaterialX/libraries`) that does not exist at runtime;
- the bundle's `libraries` directory, which does exist.

No `PXR_MTLX_*` variable is set. The dead path does no harm, but M440 should load its library from the `HdMtlxSearchPaths` entries that exist, plus `PXR_MTLX_PLUGIN_SEARCH_PATHS`.

## M440 - MaterialX Translation Core: class outline

All classes live in `Engine/Nodes/Scene/Mtlx/`.

- **`MtlxLibrary`**
  - Loads the MaterialX document once per process, from the existing `HdMtlxSearchPaths` entries plus `PXR_MTLX_PLUGIN_SEARCH_PATHS`. Thread-safe and read-only after loading.
  - Answers nodedef lookup by id, nodegraph implementation, category and nodegroup.
- **`MtlxNetwork`**
  - A plain graph read from `HdMaterialNetworkInterface`, starting at one context's terminal and keeping only reached nodes.
  - Each node holds its id, typed parameter values with `colorSpace`, and connections.
- **`MtlxTranslator`**
  - Inlines nodegraphs that the backend does not map, using flattened `_`-joined names.
  - Applies the backend's mapping per node and rejects whole materials.
  - Output: a translated `MtlxNetwork` plus diagnostics.
- **`MtlxBackend`** (an interface, implemented by `MtlxCyclesBackend` and `MtlxMoonRayBackend`)
  - Holds the target context token and the atomic set it supports.
  - Provides per-node mappings: id rename, input renames and scales, swizzles, constants, and an expand hook.
  - Provides terminal mapping for surface, displacement and volume, and `fallback()`, the whole-material magenta.
  - Provides a pre-inline reject list (e.g. `blur`).
- **`MtlxColour`**
  - Maps a parameter's `colorSpace` (empty means the project working-space default, after M440's input, nodegraph, document chain) to the OCIO working space for constants.
  - Passes texture spaces through to the backend.
- **`MtlxSceneIndex`** (`HdSingleInputFilteringSceneIndexBase`, not `HdMaterialFilteringSceneIndexBase`; see section 1, "Mechanism")
  - `GetPrim` passes non-material prims through. For a material prim it wraps the prim container so that `Get(material)` returns a wrapping material container:
    1. `GetNames()`: the input's names; if the backend context is absent and `mtlx` is present, the backend context is added.
    2. `Get(<backend>)`: if the input has the backend context, return it (native wins). Otherwise read `mtlx` from the terminal, translate, and return the result with single-token node names; on fallback, return the backend's fallback network.
    3. `Get(other)`: the input's value, unchanged (Storm's `mtlx` included).
  - Dirtiness: `_PrimsDirtied` forwards every entry, and for each locator on or under `material/mtlx` also adds `material/<backend>` (a `material` locator already covers it). Eviction uses prefix matching: a dirty entry whose locator set intersects `material` (the locator contains or is contained by it, including the empty whole-prim locator) evicts that prim's entries, and removing a prim evicts every cached entry whose path is at or below the removed path (a removed entry can name a subtree root such as `/World/Looks`). Added prims evict too.
  - Cache: keyed by material prim path plus backend token (a hash of the network is not used: the milestone's wording of a network-hash key is not implemented), holding the translated network container and diagnostics. Data sources carry no hash, so entries are not compared by content; a cache entry lives until the prim is dirtied on `material`/`material/mtlx`, re-added or removed. The cache key also includes the project's OCIO config identity and working space, so a colour-setting change cannot serve constants converted into the old space. The registry callback receives only `renderInstanceId` and `inputArgs`, and no existing `Engine/Nodes/Scene` code passes OCIO info into Hydra render setup, so M440 must pass the project's OCIO config in when the index is constructed per render instance (the same per-`renderInstanceId` lookup `MtlxDiagnostics` uses). Thread-safe for concurrent sync threads.
  - Registered at startup through `HdSceneIndexPluginRegistry` for `"Cycles"` and `"Moonray"` (phase 0, at start). Storm is not registered.
- **`MtlxDiagnostics`**: a sink per render index, keyed by `renderInstanceId`. `HydraRenderImpl` reads it to surface unsupported nodes and fallbacks.
- **USDRead**: accepts `.mtlx` through the usdMtlx file format.

Tests:

- `MtlxCoverage_Test`: the atomic set against each backend's map, with a known-unsupported JSON list.
- `MtlxParity`: section 6.
- Network-walk cases built from both fixtures: the `__all` duplicate, the terminal output name `surface`, and path flattening.
- `MtlxSceneIndex_Test`: the backend context appears only when `mtlx` is present, native wins, `''` does not block translation, and a `material/mtlx` dirty also dirties `material/<backend>` and evicts the cache entry, an empty-locator dirty evicts, removing a parent prim evicts descendants' entries, and a changed OCIO config or working space misses the cache.

## Open items

- Storm look check: belongs with M445 - USDOpenPBR Node's own UAT, not this design (section 7). The GUI viewer drawing no geometry is a separate harness limit.
- The `mtlx_ref` GUI cases in `engine`, `both` and `remap` (GLX lost on `:0`). `mtlx_ref_remap_moonray` in batch built no engine (an image-cache hit), so the remap evidence for usdMtlx comes from Cycles only.
- A non-default document `colorspace` (section 4): whether usdMtlx folds it into each input's `colorSpace` is unverified.
