# MaterialX translation: spike findings and design

This note records what M439 - MaterialX Translation Spike measured, and the design that M440 - MaterialX
Translation Core through M445 build on. It covers OpenUSD 26.08 and MaterialX 1.39.5, on Linux x86-64.

## Evidence

The spike tooling is on branch `milestone/m439-materialx-translation-spike`:

- `Engine/Nodes/Scene/MtlxSpikeFilter.cpp` is a throwaway material filter, enabled by `NATRON_MTLX_SPIKE=1`. It writes one JSON line per event to `NATRON_MTLX_SPIKE_LOG`.
- `tools/mtlx-spike/` holds the fixtures, `run-all.sh`, `t4-probe.sh`, `t4_noise.py` and `atomic_set.py`.

The fixtures:

- `mtlx_spike.usda`, USD-authored, at `/World/Looks`:
  - `OpenPbr`: `ND_open_pbr_surface_surfaceshader`. `base_color` comes from `ND_image_color3` (file `colorSpace = "srgb_texture"`). `specular_color` comes from a nodegraph `Graph`: position(object) × the graph input `scale` = 4, into `noise3d_color3`.
  - `Standard`: `ND_standard_surface_surfaceshader`, with `base_color` from `ND_checkerboard_color3`.
- `mtlx_ref.usda` references `mtlx_spike.mtlx` (the same OpenPbr material, document `colorspace="lin_rec709"`) through usdMtlx, at `/MaterialX`.

Runs:

- **GPU run**: `run-all.sh` on a rented RTX 3060 with a real Xorg display.
  - Results are under `.local/vast/runs/cloud-gpu-20261203T103504Z/out/` (called `R/` below).
  - Batch cases are `R/spike/batch/<usd>_<mode>_<renderer>.{jsonl,exr,png,log}`.
  - GUI cases are `R/spike/gui/<usd>_<mode>/`.
- **Local run**: the same AppImage, extracted at `.local/tmp/m439/appimg`, on llvmpipe. Results are in `.local/tmp/m439/local-run1/`.

Modes:

- `off`: the filter is disabled.
- `registry`: the filter is registered with `HdSceneIndexPluginRegistry`.
- `engine`: an attempted insertion into `UsdImagingGLEngine`.
- `remap`: `registry`, plus copying the `mtlx` network into the `cycles` and `moonray` contexts.

All 30 batch cases exited 0 within 3–24 s.

## 1. Does a registry filter run for every renderer, in USDRender and the viewer?

**Answer: yes, for Cycles, MoonRay and Storm, in batch USDRender and in the GUI viewer. Confidence: high.**

Batch evidence, from `R/spike/batch/mtlx_spike_registry_{cycles,moonray,storm}.jsonl`:

- `registry_callback_fired` and `filter_created` appear once per engine, with `renderInstanceId` `UsdImagingGLEngine_Cycles_0x…`.
- `engine_built` has `usesUsdImagingSceneIndex: true` in every case, so 26.08 takes the scene-index path and the registry callback is always reached.

GUI evidence, from `R/spike/gui/mtlx_spike_registry.jsonl`:

- The callback fires for `GL` at about 4 s. It fires for `Cycles` (about 246 s) and `Moonray` (about 248 s) when the script switches the renderer.
- `material`, `network`, `node` and `context_get` events follow for each renderer.
- Storm in the GUI logs no `context_get`. That viewer drew no geometry (see section 6), so Storm's sync in the viewer is unverified. Storm's sync is verified in batch.

The engine insertion point does not exist. In 26.08, `UsdImagingGLEngine` keeps the merging scene index and the terminal scene index private, and its chain builder is not virtual. Every `engine` case logs `engine_insert_unavailable`.

Not verified:

- The edge case where the callback never fires; it did not occur.
- A build without usdMtlx or hdMtlx.

### Registration recommendation

At startup, beside `registerLiveTextures`, call `HdSceneIndexPluginRegistry::RegisterSceneIndexForRenderer` once per renderer display name, with:

- display names `"Cycles"`, `"Moonray"` and `"GL"` (these are the names the delegates report);
- insertion phase 0;
- `InsertionOrderAtStart`.

The callback receives the input scene and the `renderInstanceId`. It builds the filter and binds the backend from the display name.

`HdMaterialFilteringSceneIndexBase::GetPrim` is final. The spike therefore puts a pass-through `HdSingleInputFilteringSceneIndexBase` in front of the filter to observe context requests. M440 does not need that pass-through: the filtering function alone is enough.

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

USD-authored OpenPbr, `mtlx` context (`mtlx_spike_registry_storm.jsonl`, `interface_network`):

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

usdMtlx OpenPbr, `mtlx` context (`mtlx_ref_registry_storm.jsonl`):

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

The composed stage of `mtlx_ref.usda` (local run, `natron-python`, `Usd.PrimRange`) has these shader prims under `/MaterialX/Materials/OpenPbr`:

- `Surface`;
- `NodeGraphs/Image`;
- `NodeGraphs/Graph/{Position,Scaled,Noise}`;
- `Graph/{Position,Scaled,Noise}`.

`Surface.specular_color` connects to `Graph/Noise`, so the `NodeGraphs/Graph/*` copy is never reached.

- The `mtlx` network is built from the `mtlx:surface` output, which gives 5 nodes.
- The `__all` network collects every shader under the material, which gives 8 nodes.

USD-authored materials have no such copy, so both contexts have 5 nodes. This is a second reason to walk from the terminal.

## 3. Context handling: remap in the filter, or forks that ask for `mtlx`

**Answer: remap in the filter. No change to the Cycles or MoonRay fork is needed. Confidence: high.**

What each delegate requests (`engine_built.materialRenderContexts`, and the order of `context_get`):

| Delegate | Contexts requested |
| --- | --- |
| Cycles | `cycles`, then `''` |
| MoonRay | `moonray`, then `''` |
| Storm | `glslfx`, `mtlx` |

Without remapping (`mtlx_spike_registry_cycles.jsonl`), every request returns `presentInInput false, returned false`.

- Cycles logs "Cycles finds no surface or volume for its render contexts" and renders the fallback grey: spheres around 0.14–0.20 on a 0.25 background.
- MoonRay renders 0.13 grey.

With `remap` (`mtlx_spike_remap_{cycles,moonray}.jsonl`):

- `context_get` reports `remapped true, returned true`.
- `interface_network` shows the network under `cycles` or `moonray`, with terminal `surface`.
- The delegates consume it, and fail only because the ids are untranslated `ND_*`:
  - **hdCycles** logs "Could not create node '/Surface'" and "Invalid prim name 'Graph/Noise'", then "Could not find terminal node '/Surface'". Both spheres vanish: every pixel equals the 0.25 background (`mtlx_spike_remap_cycles.exr`). hdCycles creates nodes as `AbsoluteRoot.AppendChild(name)`, so **translated node names must be single prim-name tokens**. Use `Graph_Noise`, not `Graph/Noise`.
  - **hdMoonray** logs "Couldn't find DSO for 'ND_image_color3'" and similar for every node, including `/World/Looks/OpenPbr/Graph/Position`, so nested names do not trouble it. It renders error purple (0.215, 0.043, 0.249).

Design for M440:

- The translator reads `mtlx`, translates, and writes the result under the delegate's own context (`cycles` or `moonray`).
- Storm keeps `mtlx` untouched.

### Native wins

Native wins: if the input already holds the delegate's own context, the filter passes it through.

## 4. Colour-space metadata

**Answer: a per-parameter `colorSpace` reaches the filter. The document-level colour space does not. Confidence: medium-high.**

The `file` parameter of the image node carries `colorSpace: srgb_texture` in both sources and in every context, including the remapped ones (`mtlx_ref_registry_cycles.jsonl`, `material` event). All other parameters have an empty `colorSpace`.

The `.mtlx` document's `colorspace="lin_rec709"` does not appear anywhere in the network, and neither does the `__usdPrimInfo` data that the filter sees.

Recommendation for `MtlxColour`:

- treat an empty `colorSpace` as the MaterialX default `lin_rec709`;
- map MaterialX names (`srgb_texture`, `lin_rec709`, `acescg`, …) onto the OCIO working space;
- for `color3` constants with a non-empty `colorSpace`, convert the value at translation time;
- for textures, pass the space to the delegate's texture node.

Not verified:

- A `colorSpace` authored on a `color3` constant input.
- A `.mtlx` document with a non-default `colorspace`. The unverified assumption is that usdMtlx folds it into each input's `colorSpace` (in this run every input was either explicit or default).

## 5. Inlining and the atomic set

**Answer: 540 atomic nodedefs (137 categories) after recursive nodegraph inlining of the 807 nodedefs that ship in the bundle. Confidence: high.**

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

Library groups (nodedefs/categories):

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
- Otherwise the node is unsupported, and the whole material falls back.

Inlining needs the nodedef library. The network carries only ids.

## 6. Reference evaluator (T4)

**Answer: MaterialX's GLSL renderer. OSL `testshade` is not obtainable. Confidence: high.**

OSL:

- `oslc` and `testshade` are absent from the bundle and from natron-dev.
- Ubuntu 22.04 has no `openshadinglanguage` package.
- Generating OSL source works (`R/t4/noise3d.osl`), but nothing can run it.

GLSL route (`tools/mtlx-spike/t4_noise.py`, via `t4-probe.sh`):

- Graph: `position(object) × 8 → noise3d_float(amplitude 1, pivot 0)`.
- Rendered with `MaterialXRenderGlsl.GlslRenderer` at 64×64, FLOAT, using `renderTextureSpace`, and read back to `R/t4/noise3d.exr`, channel Y.
- Range −0.7027…0.6587 on both the RTX 3060 and llvmpipe. Largest absolute difference 1.18e-6, mean −0.00668.
- Render time about 1 s. Installing pip MaterialX takes 8–11 s.

Caveat: texture-space rendering maps object-space position onto the screen quad. Parity cases must sample the same domain in Natron, a quad or a camera-facing card, or feed `texcoord` instead.

How the M440 harness calls it:

- `MtlxParity` links the bundled `libMaterialXRenderGlsl.so.1` (the AppImage has no MaterialX Python module).
- It builds a one-node document per case, renders it with `GlslRenderer::renderTextureSpace` under the existing GL test runner (Xvfb, llvmpipe), and compares against the delegate's render of the translated node.
- Tolerance is about 1e-5 for the reference across GPUs, plus whatever the backend's own sampling noise needs.
- For local probing, `t4_noise.py` stays as a Python fallback using pip MaterialX.

## 7. Storm with OpenPBR and standard_surface on a real GPU

**Answer: not verified. Confidence in the negative result: high. Its cause is outside MaterialX.**

What is established:

- Batch Storm requests `mtlx` and receives both full networks (section 2), so hdMtlx gets the input it needs.
- The environment probe finds:
  - hdMtlx linked;
  - 807 nodedefs, including `ND_open_pbr_surface_surfaceshader` and `gltf_pbr`;
  - Sdr reports `open_pbr_surface`, `standard_surface`, `image_color3` and `noise3d_color3` with source type `mtlx`.

What failed:

- **Batch USDRender Storm** renders black spheres in every mode, including `off`. The sphere mean is about 1.6e-4 with a maximum of 0.002, alpha is 1, and the background is transparent. Every batch log warns "HgiGL minimum OpenGL requirements not met… 4.5", on the GPU host as well. The headless GL context that USDRender creates for Storm is the problem, not the materials.
- **The GUI viewer** draws no geometry with any renderer: only the stage bounds and the light gizmo, with "Budget: 0 / 20000000 polys". The same happens locally. The GUI shots therefore do not show material appearance.
- The GUI script waits for Storm to converge (`natronSceneSamples -1`, `RefineConverged False`), which never happens. This is the source of the status 1 at about 253 s.
- After the first GUI run, three `mtlx_ref` cases got status 2 at 0 s because `glxinfo` saw no GL renderer on `:0`. They have no data.

M445 must re-run Storm once batch Storm has a 4.5 context, or with a GUI scene that has framed geometry.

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
- **`MtlxBackend`** (an interface; `MtlxCyclesBackend` lives in M443 and `MtlxMoonrayBackend` in M442)
  - Holds the target context token and the atomic set it supports.
  - Provides per-node mappings: id rename, input renames and scales, swizzles, constants, and an expand hook.
  - Provides terminal mapping for surface, displacement and volume, and `fallback()`, the whole-material magenta.
  - Provides a pre-inline reject list (e.g. `blur`).
- **`MtlxColour`**
  - Maps a parameter's `colorSpace` (empty means `lin_rec709`) to the OCIO working space for constants.
  - Passes texture spaces through to the backend.
- **`MtlxSceneIndex`** (`HdMaterialFilteringSceneIndexBase`)
  - Its filtering function:
    1. leaves the network alone if the backend's own context is present (native wins);
    2. otherwise reads `mtlx`, translates, and writes the result under the backend context with single-token node names;
    3. otherwise does nothing.
  - Caches results by network hash. The cache is thread-safe.
  - Registered at startup through `HdSceneIndexPluginRegistry` for `"Cycles"` and `"Moonray"` (phase 0, at start). Storm is not registered.
- **`MtlxDiagnostics`**: a sink per render index, keyed by `renderInstanceId`. `HydraRenderImpl` reads it to surface unsupported nodes and fallbacks.
- **USDRead**: accepts `.mtlx` through the usdMtlx file format.

Tests:

- `MtlxCoverage_Test`: the atomic set against each backend's map, with a known-unsupported JSON list.
- `MtlxParity`: section 6.
- Network-walk cases built from both fixtures: the `__all` duplicate, the terminal output name `surface`, and path flattening.

## Open items

- Storm appearance on a real GPU (section 7), and the empty GUI viewer.
- The `mtlx_ref` GUI cases in `engine`, `both` and `remap` (GLX lost on `:0`). `mtlx_ref_remap_moonray` in batch built no engine (an image-cache hit), so the remap evidence for usdMtlx comes from Cycles only.
- Colour space on constants, and a non-default document `colorspace` (section 4).
