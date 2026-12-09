# M446 - MaterialX Builder Nodes

Bring MaterialX nodes into `USDMaterialBuilder`, so comprehensive MaterialX networks are built in Natron and render in Storm, Cycles and MoonRay. It extends F2 - Native Shader Networks' manifest (M350 - Shader Manifest And Nodes) with entries generated from MaterialX nodedefs, adds an `mtlx` terminal set to `ShaderOutput` (M352 - USDMaterialBuilder Node), and adds two MaterialX builder presets. MaterialX defines one nodedef per type variant (about 1,000 in the standard libraries). Natron shows one node per node name (about 250) with a Type knob instead. Member of F26 - MaterialX Rendering (user, 2026-12-09): branches off and merges into `feature/f26-materialx-rendering`; the Feature's UAT covers it.

## Scope

**In:**
- Manifest entries for every node in MaterialX's stdlib, pbrlib and bxdf libraries, and for custom libraries found on `PXR_MTLX_PLUGIN_SEARCH_PATHS` at startup.
- One Natron shader node per MaterialX node name, with a Type knob choosing the nodedef. The type follows the first connection, and mismatched links are refused by the shader data-kind check.
- Every nodedef input as a knob, promotable to a port per M350 - Shader Manifest And Nodes' rules; labels are readable script names; panel groups from `uifolder`; docs and tooltips from the nodedef's `doc`.
- Multi-output nodes (`separate3`, `extract`…) with named outputs, using M349 - Shader Node Spike's named-output mechanism.
- `ShaderOutput` gains `mtlx` surface, displacement and volume terminals; the network authors under `<material>/mtlx/<node>` with `info:id` the chosen nodedef, non-default values and connections.
- Builder presets `USDMaterialXOpenPBRBuilder` (open_pbr_surface on the mtlx surface terminal) and `USDMaterialXStandardSurfaceBuilder` (standard_surface), as menu items that create `USDMaterialBuilder` with that starter network, the way Merge's presets create `Merge`.

**Out:**
- The native presets (`USDCyclesPrincipledBSDFBuilder`, `USDMoonRayDwaBaseBuilder`) and the blank builder: M352 - USDMaterialBuilder Node.
- Translation and rendering: F26 - MaterialX Rendering.
- An automatic preview for MaterialX networks: none. Storm reads `mtlx` itself, so M356 - Automatic Preview Shader needs no MaterialX source.

**Edge cases:**
- Changing a node's Type: knobs are rebuilt; values carry over where the types convert (float to colour is broadcast, colour to float takes the first channel, otherwise reset to default); connections that no longer type-check are cut, and the node warns naming them.
- MaterialX and native shader nodes in one network: refused by the data-kind check; each context's network is separate.
- A custom library missing at load: the node loads as `MissingPluginNode`, keeping its values and connections, as M350 - Shader Manifest And Nodes does for renderer upgrades.
- A nodedef that the active renderer's backend can't translate: authors normally; the render shows F26's fallback and warning.

**Assumptions:**
- M350 - Shader Manifest And Nodes' manifest schema can carry a node with several nodedefs selected by a Type knob. P1.T1 extends it if it can't.

## Phase 446.1: Nodes

- [ ] M446.P1.T1 — MaterialX node layouts at startup
  - files: new `Engine/Nodes/Scene/Shaders/MtlxManifest.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderManifest.{h,cpp}`, `Tests/Scene/MtlxManifest_Test.cpp`
  - approach:
    - Build the layouts at startup from `MtlxLibrary::standard().document()->getNodeDefs()` (`MtlxLibrary.cpp:56-84`, the library the translator resolves against). Group the nodedefs by node name, and keep stdlib, pbrlib and bxdf plus custom libraries on `PXR_MTLX_PLUGIN_SEARCH_PATHS`; drop targets, lights and mdl.
    - For each name, register an `addLayoutBuilder` and a `registerPlugin` (`NetworkNode.h:216-238`) from `registerBuiltinShaderPlugins()` (`ShaderManifest.cpp:1077-1119`), with target `mtlx` and grouping `Shader/MaterialX`.
    - Register the `mtlx` type table, colour and label in `registerShaderPortTypeTables()` (`:1039`), with no `PortConversions`, because MaterialX has no implicit conversions. Sharing no targets keeps MaterialX and native nodes from connecting (`NetworkNode.cpp:1124-1136`).
    - `uifolder` becomes the knob group, `doc` the hint, and uniform inputs become not linkable. Labels come from `shaderLabelFromScriptName`.
  - verify: gtest checks that `add` lists every type variant; that `open_pbr_surface` has every input of its nodedef; and that a library on a temporary `PXR_MTLX_PLUGIN_SEARCH_PATHS`, set before first use as `MtlxTranslator_Test.cpp:134` does, registers its node.
  - size: L
- [ ] M446.P1.T2 — MtlxShaderNode with a Type knob
  - files: `Engine/Nodes/Scene/Shaders/NetworkNode.{h,cpp}`, new `Engine/Nodes/Scene/Shaders/MtlxShaderNode.{h,cpp}`, `Tests/Scene/MtlxShaderNode_Test.cpp`
  - approach:
    - Add virtual hooks to `NetworkNode`: a per-node input `PortDescriptor` used by `checkConnection` (`:1113-1146`); an input-connected hook; a pre-load hook (the current `onKnobsAboutToBeLoaded`, `onInputChanged` and `onInputConnectionChanged` are `FINAL`, `NetworkNode.h:473-479`); and a virtual per-node shader id.
    - Follow `ShaderParameter`'s Type knob pattern (`ShaderParameter.h:113-120`, `.cpp:287,448`): the varying outputs, `followPipeInput`, and refreshing the value knobs.
    - The first connection to an untyped node picks the matching type.
    - Changing the Type rebuilds the knobs, with the carry-over rules in Scope **Edge cases**, and cuts any link that no longer type-checks with a warning naming it.
  - verify: gtests check that connecting a color3 output to a new `add` sets color3; that switching to float carries the first channel; that an incompatible downstream link is cut with a warning naming it; and that a non-default Type survives save and load.
  - size: L
- [ ] M446.P1.T3 — Author the mtlx terminals
  - files: `Engine/Nodes/Scene/Shaders/ShaderOutput.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp`, `Tests/Scene/USDMaterialBuilderMtlx_Test.cpp`
  - approach:
    - Add `mtlx` surface, displacement and volume terminals to `ShaderOutput` (`:193-230`, `layout.targets` at `:224`), with the types `surfaceshader`, `displacementshader` and `volumeshader`.
    - Authoring writes `<material>/mtlx/<node>`. `info:id` is the node's chosen nodedef (for example `ND_add_color3`), taken from the virtual shader id at `ShaderAuthoring.cpp:470`. Extend `portValueType` (`:1000`) with MaterialX types, and take each output's type from its nodedef.
    - Authoring matches what `USDOpenPBR` authors and what `MtlxSceneIndex` consumes (`MtlxSceneIndex.cpp:343`, `MtlxTranslator.cpp:569`).
  - verify: a gtest builds open_pbr_surface fed by noise3d through separate3. It checks the expected prims, ids and named-output connections; that the network round-trips save and load; and that `MtlxSceneIndex` translates it for Cycles with no fallback.
  - size: M
- [ ] M446.P1.T4 — MaterialX in Parameters
  - files: `Engine/Nodes/Scene/Shaders/ShaderParameter.{h,cpp}`, `Tests/Scene/MtlxShaderNode_Test.cpp`
  - approach: `ShaderParameter` gains the `mtlx` target (`ShaderParameter.cpp:445`), with MaterialX types for its Type knob, so a material's promoted inputs work with MaterialX networks as with native ones. It authors as the material interface input connected to the nodes.
  - verify: gtest checks that a Parameter feeding an open_pbr_surface's base_color authors a material input and connection, and that the translator resolves it.
  - size: M
- [ ] M446.P1.T5 — Add the MaterialX builder presets
  - files: `Gui/Resources/PyPlugs/initGui.py` (the `presets` list at `:120-125`), `Engine/Nodes/Scene/docs/USDMaterialBuilder.md`, `Tests/gui/material_builder_mtlx_presets.py`
  - approach:
    - Add `USDMaterialXOpenPBRBuilder` and `USDMaterialXStandardSurfaceBuilder` as entries beside the existing presets in the USD/Materials menu. Each creates a `USDMaterialBuilder` with the surface node wired to `mtlx_surface`.
    - Document both, and MaterialX building in general.
    - Model the GUI script on `Tests/gui/material_builder_workflow.py`.
  - verify: the GUI script creates each preset under Xvfb at 1920x1080 and finds the wired network inside. One screenshot per preset is sent to the user.
  - size: M
- [ ] M446.P1.T6 — A custom library missing at load
  - files: `Tests/Scene/MtlxShaderNode_Test.cpp`
  - approach: a project with a node from a custom library loads after the library's search path is removed. Loading goes through the generic `MissingPluginNode` path (`AppInstance.cpp:1846`), and no new code is expected.
  - verify: gtest checks that the node loads as `MissingPluginNode` and keeps its values and connections.
  - size: M

## Phase 446.2: Proof

- [ ] M446.P2.T1 — Render builder networks everywhere
  - files: `Tests/Scene/USDMaterialBuilderMtlxRender_Test.cpp`, reference crops (≤256 px, half-float, zip)
  - approach:
    - Build an OpenPBR network with a fractal3d into base colour, an image into roughness, and a displacement. Render it through `USDRender` in Cycles and MoonRay.
    - Edit one inner knob and render again.
    - Storm is checked structurally, as in `USDOpenPBRRender_Test.cpp:425-470`; its look is checked at F26's UAT.
  - verify: gtest checks that Cycles and MoonRay each match their reference crop with no fallback warning, and that the edit changes both renders. Storm's network reaches hdSt with its nodedefs.
  - size: M

**Verification gate:** release gate green per `.local/build-mode`; `MtlxShaderNode_Test`, `USDMaterialBuilderMtlx_Test` and `USDMaterialBuilderMtlxRender_Test` pass; `MtlxManifest_Test` passes; `material_builder_mtlx_presets.py` passes under Xvfb; the user OKs the screenshots. The AppImage test is part of F26 - MaterialX Rendering's UAT.

## Decisions

- 2026-11-15 — **One node per MaterialX node name with a Type knob (user, grilling):** about 250 nodes instead of about 1,000 typed ones.
- 2026-11-15 — **Builder presets instead of a starter rule (user):** a plain builder starts blank; presets create it with a starter network, like Merge's presets. MaterialX OpenPBR and Standard Surface presets here; Cycles Principled BSDF and MoonRay DwaBaseMaterial presets in M352 - USDMaterialBuilder Node.
- 2026-11-15 — **MaterialX and native nodes never share a network:** each render context's network is separate in USD and the delegates read one context each.
- 2026-12-09 — **Brought into F26 - MaterialX Rendering (user):** MaterialX support isn't done without authoring in USDMaterialBuilder. F26 waits for this member before it ships; the F26 UAT already run carries over, and only the builder part needs re-checking.
- 2026-12-09 — **Freshness re-plan at claim (PM, from an opus consultant's check):**
  - Layouts are built at startup from the MaterialX library the translator already loads, not generated into a committed JSON. That gives one path for standard and custom libraries, and the layouts can't drift from what the renderers translate against. The cost is parsing about 1,000 nodedefs at launch.
  - Typing uses new `NetworkNode` hooks and follows `ShaderParameter`'s Type-knob pattern.
  - MaterialX and native nodes are kept apart by sharing no targets.
  - Parameters gain the `mtlx` target. This follows the usual lookdev tools, where promoted material inputs work on MaterialX networks; the user may overrule it.
  - Storm is checked only structurally in CI.
