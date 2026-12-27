# M1080 - USDEditMaterial Node

A `USDEditMaterial` scene node opens a MaterialX material that is already on the stage as a shader network, and writes back only what the user changes. Pick a material, press Load, and its shaders appear inside the node as the same nodes `USDMaterialBuilder` uses. The edited material leaves at the same prim path, so assignments keep working. The motivating asset is `.local/tantive-iv`: 12 materials exported from Blender, most with about 140 shaders, that don't render in Cycles or MoonRay today. The node also marks the shaders a chosen renderer can't translate, so the user knows what to replace. Code references are to origin/main on 2026-12-26; re-check them at claim. Member of F67 - Material Editing.

## Scope

**In:**
- A node with a Scene input, a Material Path with the usual prim picker, Load, Reset To Scene, and Image inputs made by inner Inputs as on `USDMaterialBuilder`.
- Loading MaterialX surface, displacement and volume networks: shaders with their values and links, nodegraphs as Groups, and material inputs as Parameters.
- Writing back only changed values, changed links, and added or deleted shaders.
- Adding any shader inside, including native Cycles and MoonRay ones on their own terminals, so one renderer can get a different network.
- Load again keeps edits and refreshes the rest. Reset To Scene discards the edits after asking.
- An Edit Material entry in the Scene Graph panel's row menu that creates and loads the node.
- A Check Renderer choice, here and on `USDMaterialBuilder`, that marks the shaders Cycles or MoonRay can't translate, with the reason.
- Docs, icon, and a place in the USD Materials toolbar submenu.

**Out:**
- Loading Cycles, MoonRay and Preview Surface networks: M1081 - Edit Native Shader Materials. They pass through untouched here.
- Translating `heighttonormal` in Cycles: M1082 - Cycles Height To Normal.
- Converting BSDF networks to OpenPBR, by button or at render: none (user, 2026-12-26). The user rebuilds them by hand.
- Editing several materials in one node: none (user, 2026-12-26). Chain nodes.
- Changing values by pattern across materials: `USDShaderTweak` does it.
- Writing the edit into the asset's own file: none. `USDWrite` exports the result.
- Choosing the colour space of a MaterialX texture: none here; the loaded one is kept.

**Edge cases:**
- Material Path empty, missing, or not a material: Load reports why and changes nothing. The scene passes through.
- Material inside an unloaded payload: Load says so and doesn't load the payload.
- Material inside an instance: it can't be overridden there. Load refuses, naming the instance, as `USDShaderTweak` warns.
- Material with no MaterialX network: Load says which networks it has, and that they can't be opened yet.
- Shader with no node for it (unknown nodedef, or no `info:id`): a read-only placeholder shows its id and outputs, and the prim is left as it is.
- Older nodedef version (`ND_standard_surface_surfaceshader_100`): opens as the current version's node; the authored id stays unless the user changes the Type. Inputs the node lacks are listed in a warning and kept.
- Shader no terminal reaches: not loaded. The count is reported.
- Time-sampled input: loaded as an animated knob; written back only if edited.
- Colour space on an input: kept, because the opinion below it still applies.
- MaterialX shaders on the universal `outputs:surface`: loaded when there is no `mtlx` output, and written back to the output they came from.
- The material also has a native output for a renderer: that renderer uses it and won't show MaterialX edits, so the node warns, naming the renderer.
- Upstream scene changes after Load: unedited values follow the scene at render, while the knobs show what was loaded until Load is pressed again. An edit whose shader is gone is skipped with a warning.
- Knob set back to its loaded value: nothing is written for it.
- Loaded node pasted, here or elsewhere: it counts as an added shader.
- Loaded node renamed: only the node's name changes. The prim keeps its path.
- Two edit nodes in a chain on one material: the second loads the first one's result.
- Loading about 200 shaders: the UI stays responsive while the stage is read, and Load is one undo step.

**Assumptions:**
- `NodeGroup` can hold a fixed Scene input ahead of the Inputs-made ones. M1080.P1.T1 settles it; `NetworkNodeLayout::graphInput` nodes, which users can't delete, are the nearest precedent.
- Overs that block or replace connections on asset prims compose correctly in all three delegates. M1080.P2.T2 and M1080.P5.T1 prove it.

## Phase 1080.1: Loading

- [x] M1080.P1.T1 — Add the node with a Scene input
  - files: new `Engine/Nodes/Scene/USDEditMaterial.{h,cpp}`, `Engine/AppManager.cpp` (~2376), `Engine/CMakeLists.txt`, new `Tests/Scene/USDEditMaterial_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: subclass `NetworkBuilder` with the builder's shader targets. Input 0 is Scene, the rest are Images. It creates its Output node like `USDMaterialBuilder::populateNewGraph()`, and holds a Material Path with the picker. With no edits it emits the incoming scene and no layer. Move what it shares with `USDMaterialBuilder` (Image input facts, frame-varying metadata, warnings) into helpers both call.
  - verify: gtest — the incoming scene passes through unchanged; adding an inner Input gives input 1 the Image kind and leaves input 0 a Scene; both survive save and load.
  - size: L

- [x] M1080.P1.T2 — Read a stage material into a description
  - files: new `Engine/Nodes/Scene/Shaders/MaterialReader.{h,cpp}`, new `Tests/Scene/MaterialReader_Test.cpp`, new small `.usda` fixtures under `Tests/fixtures/material-edit/`, `Tests/CMakeLists.txt`
  - approach: a function from a stage and path to a plain struct: terminals, shaders, nodegraphs, interface inputs, values with time samples, connections, and problems. It creates no nodes, so it can run off the main thread. Walk from the terminals, never over all prims, and accept any output name (`docs/materialx-translation.md` explains why). Hand-write a fixture with the Blender shape: BSDF mixes in one nodegraph with outputs only, an `ND_surface` outside it, a preview surface on `outputs:surface`, and an unreached shader with no `info:id`.
  - verify: gtest — each edge case in Scope that concerns reading has a fixture and an asserted description; the usdMtlx duplicate nodegraph is not read.
  - size: L

- [x] M1080.P1.T3 — Placeholder for shaders without a node
  - files: new `Engine/Nodes/Scene/Shaders/ShaderPlaceholder.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp`, `Tests/Scene/USDEditMaterial_Test.cpp`
  - approach: a network node showing the prim path and shader id read-only, with the outputs found on the stage and no inputs. Connecting to it authors a connection to the existing prim; the prim itself is never authored. Users can't create one from the menu.
  - verify: gtest — it saves and loads with its outputs; a new shader connected to it authors the connection and nothing under the placeholder's prim.
  - size: M

- [x] M1080.P1.T4 — Build the network from the description
  - files: new `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.{h,cpp}`, `Engine/Nodes/Scene/Shaders/MtlxShaderNode.{h,cpp}`, `Tests/Scene/USDEditMaterial_Test.cpp`
  - approach: create nodes from nodedef ids through `findMtlxNodeVariants()`, set the Type before the links, then knobs, Parameters and Groups, and wire the Output. Each node saves the prim it came from in a secret knob, and the node saves the loaded values and links as the baseline edits are measured against. Lay each graph out left to right by distance from the output, with no overlaps, in linear time. Create without undo entries or per-node refreshes; the caller groups the step.
  - verify: gtest — loading the Blender-shaped fixture gives the expected nodes, values, links and one Group; no two nodes overlap; a generated 200-shader material loads with a node-creation count and refresh count linear in its size.
  - size: L

- [x] M1080.P1.T5 — Fill Groups in linear time, and keep what write-back needs
  - files: `Engine/Nodes/Network/NetworkGroup.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderGroup.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderParameter.{h,cpp}`, `Engine/Nodes/Scene/USDEditMaterial.{h,cpp}`, `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.cpp`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp`, `Tests/Scene/MaterialNetworkLoader_Test.cpp`
  - approach: a batch guard so adding nodes to a Group, and setting its connectors, refreshes its ports once at the end instead of per node. A saved source-prim knob on Groups, Parameters and Group Inputs and Outputs, like the shader nodes have, so a rename never changes the prim. The baseline saved on `USDEditMaterial` with the node. Authoring writes the kept colour spaces and inputs, and keeps the authored output name when a terminal read an output by another name.
  - verify: gtest — a 200-shader material inside one Group loads with counts linear in its size; every loaded node knows its prim after a rename and a save and load; the baseline survives save and load; authoring a fresh load keeps the colour spaces, kept inputs and output names.
  - size: L

## Phase 1080.2: Writing back

- [x] M1080.P2.T1 — Write only changed values
  - files: new `Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.{h,cpp}`, `Engine/Nodes/Scene/USDEditMaterial.cpp`, new `Tests/Scene/USDEditMaterialAuthoring_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: compare each loaded node with the baseline, not with knob defaults, and author differing values as overs at the original prim through `SceneLayerEmitter`. A value set to its default is authored explicitly. Edits to a Parameter or a Group's control go to the material's or NodeGraph's input. Reuse `inputValueType()` and `authorValue()` from `ShaderAuthoring`, and author with the stage's own type for that input.
  - verify: gtest — a fresh load authors an empty layer; one edited value authors exactly one attribute; setting it back empties the layer again; after an upstream change to another input, the composed material has both values; animated edits author samples.
  - size: L

- [ ] M1080.P2.T2 — Write links, additions and deletions
  - files: `Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.cpp`, `Engine/Nodes/Scene/Shaders/ShaderAuthoring.{h,cpp}`, `Tests/Scene/USDEditMaterialAuthoring_Test.cpp`
  - approach: a changed link replaces the connection list explicitly, so the weaker one can't merge in. A removed link authors an empty list plus the knob's value. Added shaders and Groups are authored in full in the scope of the container they sit in, with a name not used on the stage. Deleting a loaded shader breaks its links and deactivates its prim. Changing a terminal replaces that material output only.
  - verify: gtest — each case checked on the composed stage through `UsdShadeConnectableAPI`; an added OpenPBR surface fed by a loaded image replaces the MaterialX surface; undoing a deletion empties the layer; a Dwa material added on the MoonRay terminal leaves the `mtlx` output alone.
  - size: L

- [ ] M1080.P2.T3 — Warn when an edit can't show
  - files: `Engine/Nodes/Scene/USDEditMaterial.cpp`, `Tests/Scene/USDEditMaterial_Test.cpp`
  - approach: messages on the node for the cases Scope lists: an edited shader gone from the scene, the material gone or instanced, a native output that hides the edit from a renderer, and a Material Path changed since Load. Everything else still applies.
  - verify: gtest — each case gives one message naming the prim, and it clears once fixed.
  - size: M

## Phase 1080.3: Load and Reset

- [ ] M1080.P3.T1 — Load button, keeping edits
  - files: `Engine/Nodes/Scene/USDEditMaterial.{h,cpp}`, `Gui/GuiApplicationManager.cpp` (~1265), new `Gui/MaterialLoader.{h,cpp}`, `Tests/Scene/USDEditMaterial_Test.cpp`
  - approach: read the input scene off the main thread with `SceneNodeStageSource`, as `ShaderTweakPicker` does, with the viewer's loaded payloads and no others. Then build the network in one undo step. If a network of the same material is loaded, merge: unedited values, links and shaders take the scene's state, new ones appear, removed ones go, edits stay, and edits with no prim left are listed. Loading a different Material Path over edits asks first. Expose a Python call for scripts.
  - verify: gtest — edit two values, change a third, add and remove shaders upstream, Load: edits kept, the rest current; one undo restores the previous network and baseline.
  - size: L

- [ ] M1080.P3.T2 — Reset To Scene
  - files: `Engine/Nodes/Scene/USDEditMaterial.cpp`, `Gui/MaterialLoader.cpp`, `Tests/Scene/USDEditMaterial_Test.cpp`
  - approach: a second button that asks for confirmation when there are edits, then replaces the whole network with the scene's current material, in one undo step.
  - verify: gtest — after edits, Reset leaves an empty layer and undo restores the edits.
  - size: M

- [ ] M1080.P3.T3 — Edit Material in the Scene Graph panel
  - files: `Gui/SceneGraphPanel.cpp` (`showRowMenu` ~3055), `Gui/SceneSelectionActions.{h,cpp}`, new `Tests/gui/usd_edit_material_menu.py`
  - approach: an entry enabled for a single Material prim, or a prim with a bound material, which it names. It creates a `USDEditMaterial` after the viewed node as Create From Selection does, sets Material Path, loads, and opens the panel, as one undo step. When disabled, its tooltip says why.
  - verify: the GUI script picks a mesh and a material and gets a loaded node for each; one undo removes it.
  - size: M

## Phase 1080.4: Which shaders a renderer can't use

- [x] M1080.P4.T1 — Find the shaders a renderer can't translate
  - files: new `Engine/Nodes/Scene/Shaders/RendererSupport.{h,cpp}`, `Engine/Nodes/Scene/USDEditMaterial.cpp`, `Engine/Nodes/Scene/USDMaterialBuilder.{h,cpp}`, new `Tests/Scene/RendererSupport_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: a Check Renderer knob (None, Cycles, MoonRay; default None) on both nodes, listing the registered MaterialX backends rather than fixed names. For each MaterialX node a terminal reaches, ask `MtlxTranslator::supports()` for its nodedef and keep the reason. Placeholders count as unsupported. It is not part of the scene hash.
  - verify: gtest — in the Blender-shaped fixture, MoonRay marks the BSDF nodes and `heighttonormal`; an OpenPBR network marks nothing; the result agrees with `MtlxTranslator::translate()` on which nodes fail; changing the knob doesn't re-author the layer.
  - size: M

- [x] M1080.P4.T2 — Show the marks in the graph
  - files: `Gui/NodeGui.cpp`, `Engine/Nodes/Network/NetworkNode.{h,cpp}`, new `Tests/gui/usd_edit_material_marks.py`
  - approach: use the graph's existing warning badge, with the reason as its tooltip; a Group is marked when something inside is. Marks refresh after an edit, off the main thread for large networks, and clear on None. The node's panel gives the count.
  - verify: the GUI script chooses MoonRay, finds the marks inside and on the Group, rewires to an OpenPBR surface and sees them clear; screenshots go to the user, one file each.
  - size: M

## Phase 1080.5: Together

- [ ] M1080.P5.T1 — Prove edits render
  - files: new `Tests/Scene/USDEditMaterialRender_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: on a sphere with the Blender-shaped fixture, without `heighttonormal`: load, change the base colour, render Cycles. Then replace the BSDF network with an OpenPBR surface using the loaded image, and render MoonRay. Swap a texture for an Image input. Check Storm structurally.
  - verify: gtest — each render changes as the edit says; MoonRay shows its fallback before the edit and the image's colour after it, with no fallback warning.
  - size: L

- [ ] M1080.P5.T2 — Check the workflow end to end, and document it
  - files: new `Tests/gui/usd_edit_material.py`, new `Engine/Nodes/Scene/docs/USDEditMaterial.md`, `Gui/Resources/Images/NativeNodes/USDEditMaterial.png`, `Engine/CMakeLists.txt`
  - approach: at 1920x1080 under Xvfb: load a material, dive in, enter the Group, edit, rewire, save, reload, Load again and Reset. The docs cover the workflow, what is written back, and rebuilding a BSDF material as OpenPBR for MoonRay. Use the committed fixture. `.local/tantive-iv` is for the UAT and must never be committed.
  - verify: the script passes; screenshots of the panel, the network and the viewer go to the user, one file each.
  - size: M

**Verification gate:** the release gate is green; `USDEditMaterial*_Test`, `MaterialReader_Test`, `RendererSupport_Test`, `USDMaterialBuilder*_Test` and `USDShaderTweak*_Test` pass; the `usd_edit_material*.py` scripts pass under Xvfb; the user OKs the screenshots. The UAT of F67 - Material Editing includes opening a Tantive material, rebuilding it for MoonRay and rendering it.

## Decisions

- 2026-12-26 — **A new in-line node, not a Scene input on the builder or a copied network (user):** the material stays at its path and assignments keep working. The builder keeps one job, creating materials.
- 2026-12-26 — **Only changes are written (user):** later asset updates come through, and shaders without a node survive. The cost is a saved baseline to compare against.
- 2026-12-26 — **One material per node (user):** simple to read in the graph. Edit several by chaining.
- 2026-12-26 — **Load again offers both behaviours (user):** Load keeps edits and refreshes the rest; Reset To Scene starts over after asking.
- 2026-12-26 — **MoonRay-incompatible materials are rebuilt by hand, with problem shaders marked (user):** no automatic conversion of BSDF networks to OpenPBR.
- 2026-12-26 — **MaterialX first (user):** other shader types follow in M1081 - Edit Native Shader Materials.
- 2026-12-26 — **What the Tantive asset showed (cat-plan, read with pxr):** 11 of 12 materials use `ND_heighttonormal_vector3`, the only nodedef in it that Cycles lists as unsupported. MoonRay also lacks its BSDF and EDF mixing nodes and `artistic_ior`. Each material also has a preview surface on `outputs:surface`. It has 30 unreached shaders without an `info:id`.
- 2026-12-27 — **P1.T5 added (cat-pm):** the loader found Groups refresh their ports per added node, and that Groups, Parameters and connectors had no source prim; both block write-back and the 200-shader edge case. P1 tasks are checked off on syntax checks; their gtests run at the phase gate.
