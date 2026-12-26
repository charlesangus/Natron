# M1079 - Shader Groups

Let a material network hold Groups. Inside `USDMaterialBuilder` a Group gathers shaders behind typed inputs and outputs, and it is written to USD as a `NodeGraph` prim. The kernel networks already have this (`KernelGroup`, with typed Group Input and Group Output connectors); this milestone brings the same thing to shaders. USDEditMaterial needs it, because MaterialX assets keep most of their shaders in nodegraphs: the 12 materials of `.local/tantive-iv` hold one nodegraph each, with up to about 180 shaders. Code references are to origin/main on 2026-12-26; re-check them at claim. Member of F67 - Material Editing.

## Scope

**In:**
- A Group for shader networks, listed in the builder's node menu, that nests to any depth.
- Shader Group Input and Group Output connectors with a Port Name and a Type covering every port type of every shader target, including MaterialX's BSDF, EDF, VDF and shader types.
- A value for each group input that takes one, shown on the Group's panel and used when nothing is connected.
- Authoring as `UsdShadeNodeGraph`, with interface inputs and outputs, in every shader target.
- Parameters and promoted knobs of shaders inside a Group.

**Out:**
- Loading nodegraphs from a stage: M1080 - USDEditMaterial Node.
- Saving Groups as reusable library nodes or custom nodedefs: none.
- Collapsing a selection into a Group: only if `KernelGroup` already offers it and it works for shaders unchanged.
- Opening the group's graph framed: M957 - Sub-Graphs Open Framed.

**Edge cases:**
- An unconnected group input of a type with no value (BSDF, surface shader): the inner inputs it feeds are left unauthored, so the shader's own default applies.
- A Group Output with nothing connected inside: what reads it is not authored, and the node warns, naming the Group and output.
- Two connectors with one Port Name: refused with the message `KernelGroup` gives.
- A Port Name that isn't a USD identifier: sanitized as Parameter names are, with the knob showing what the user typed.
- A Group holding shaders of several targets: its shaders are authored under each target that reaches them, as today, so the NodeGraph appears once per target.
- An image Input stays outside Groups; the image port of a shader inside takes an image through a Group Input of the file type.
- A shader inside a Group and one outside with the same name: no clash, because the NodeGraph is its own namespace.

**Assumptions:**
- `KernelGroup`'s logic can move into a shared base class without changing kernel behaviour. If it can't, the shader Group follows its structure in its own class.
- Storm, and the MaterialX translation, already accept nested NodeGraphs, since assets are authored that way. M1079.P2.T3 proves it.

## Phase 1079.1: The Group node

- [ ] M1079.P1.T1 — Move the generic half of KernelGroup into a shared base
  - files: new `Engine/Nodes/Network/NetworkGroup.{h,cpp}`, `Engine/Nodes/Network/Kernel/KernelGroup.{h,cpp}`, `Engine/CMakeLists.txt`
  - approach: port order, Port Names, input and output lists, `refreshGroupPorts()`, `checkPortInput()`, the connector notifications and `getProblem()` move to a `NetworkGroup` base. Kernel types, the default connectors and the plug-in ids stay in `KernelGroup`. No behaviour change.
  - verify: `KernelGroup_Test`, `KernelContextNodes_Test`, `GeoKernelGraph_Test` and `ParticleKernelGraph_Test` pass unchanged.
  - size: L

- [ ] M1079.P1.T2 — Add ShaderGroup and its connectors
  - files: new `Engine/Nodes/Scene/Shaders/ShaderGroup.{h,cpp}`, `Engine/AppManager.cpp` (builder registration, ~2376), new `Tests/Scene/ShaderGroup_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: subclass `NetworkGroup` for the shader targets and register it with `inNetworkMenu` true. The connectors' Type lists the shader port types by target; a connector picks its type from its first connection, as `ShaderParameter::followPipeInput()` does. A new Group starts with one Group Input and one Group Output.
  - verify: gtest — a Group can be created in a `USDMaterialBuilder` and in another Group, and is refused in the main graph; a color3 pipe types a new connector color3; a BSDF output refuses a color3 input; ports survive save and load, and a rename keeps its connections.
  - size: L

- [ ] M1079.P1.T3 — Values for group inputs on the Group's panel
  - files: `Engine/Nodes/Scene/Shaders/ShaderGroup.{h,cpp}`, `Tests/Scene/ShaderGroup_Test.cpp`
  - approach: each Group Input holds one value knob per type that has values, reusing `ShaderParameter`'s value attributes, and shows it on the Group's panel as an alias in port order. A connected input disables its knob. Labels are readable port names.
  - verify: gtest — editing the panel control changes the connector's value; connecting the input disables it; undo restores both; a surface-shader input adds no control.
  - size: M

- [ ] M1079.P1.T4 — File inputs for every target, and retyping from inside
  - files: `Engine/Nodes/Network/NetworkPorts.{h,cpp}`, `Engine/Nodes/Network/NetworkNode.{h,cpp}`, `Engine/Nodes/Scene/Shaders/ShaderGroup.{h,cpp}`, `Tests/Scene/ShaderGroup_Test.cpp`
  - approach: a Group Input may feed an inner image port of any target when its type is that port's own type on a shared target, so the `string` image ports of Cycles and MoonRay take a Group Input as MaterialX's `filename` and Preview's `asset` ports do; a Parameter is still refused. A Group Input also takes its type from the first inner node connected to it, as it does from a drawn pipe: an upstream connection callback, plus a saved, undoable "type set by hand" flag like the Group Output's, so a hand-picked type is never overwritten and an Input that already has readers keeps its type.
  - verify: gtest — a Cycles and a MoonRay image port each take a string Group Input, and a color3 one is refused; connecting an inner color3 input to a fresh Group Input types it color3, undo restores it, a hand-set type survives, and an Input with a reader keeps its type.
  - size: L

## Phase 1079.2: Authoring

- [ ] M1079.P2.T1 — Author Groups as NodeGraphs
  - files: `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` (`authorSource` ~428, `authorShader` ~520), new `Tests/Scene/ShaderGroupAuthoring_Test.cpp`, `Tests/CMakeLists.txt`
  - approach: when a source is a Group, define a `UsdShadeNodeGraph` at the Group's name under the current scope, author its interface inputs (value or connection) and outputs, and author what its Group Outputs reach inside that prim. A shader reading a Group Input connects to the NodeGraph's input. Only reached shaders and inputs are authored, each once per target. Take the parent path as an argument instead of building it from the material path.
  - verify: gtest — a two-level Group in a MaterialX network gives the expected prims, types and connections; `UsdShadeConnectableAPI` resolves the surface's input through both levels to the right shader; an unreached shader is absent.
  - size: L

- [ ] M1079.P2.T2 — Parameters, promoted knobs and hashing through Groups
  - files: `Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` (`authorPromoted` ~703, `authorParameter` ~814), `Engine/Nodes/Network/NetworkBuilder.cpp` (`getResultUpstreamNodes`, hash methods), `Tests/Scene/ShaderGroupAuthoring_Test.cpp`
  - approach: USD lets a connection reach only its own container's interface, so a Parameter or promoted knob inside a Group authors the material's input plus a pass-through input on each NodeGraph between. Edits and animation inside a Group must change the builder's hash and its frame-varying flag, at any depth.
  - verify: gtest — one Parameter two Groups deep drives a shader and the resolved value is the material's; editing a knob in the inner Group changes the builder's hash; moving a node doesn't; an animated inner knob makes the builder frame-varying.
  - size: L

- [ ] M1079.P2.T3 — Prove Groups render
  - files: new `Tests/Scene/ShaderGroupRender_Test.cpp`, `Tests/CMakeLists.txt`, `Engine/Nodes/Scene/Shaders/PreviewTranslation.cpp`
  - approach: build the same OpenPBR network flat and with its textures and a BSDF mix inside a Group, and render both in Cycles; for MoonRay leave the BSDF mix out. Do the same with native Cycles and MoonRay networks. The delegates don't all read NodeGraphs from a native context, so fix what fails where the network is authored or flattened for Hydra. The automatic preview must look through Groups. Check Storm structurally, as `USDOpenPBRRender_Test` does.
  - verify: gtest — each grouped render equals its flat one within the renderer's noise, and the preview surface is the same for both.
  - size: L

## Phase 1079.3: Using it

- [ ] M1079.P3.T1 — Check Groups in the graph, and document them
  - files: new `Tests/gui/shader_group.py`, `Engine/Nodes/Scene/docs/USDMaterialBuilder.md`, new `Engine/Nodes/Scene/docs/ShaderGroup.md`, `Gui/` files only where a kernel-only assumption stops the shader Group working
  - approach: script the workflow at 1920x1080 under Xvfb: create a Group from the Tab menu, dive in, add shaders, wire the connectors, edit a value on the panel, save and reload. Reuse the helpers in `Tests/gui/shader_graph_util.py`.
  - verify: the script passes; screenshots of the outer network and of the inside of the Group go to the user, one file each.
  - size: M

**Verification gate:** the release gate is green; `ShaderGroup*_Test`, `KernelGroup_Test`, `USDMaterialBuilder*_Test` and `MtlxShaderNode_Test` pass; `shader_group.py` passes under Xvfb; the user OKs the screenshots. Acceptance is at the UAT of F67 - Material Editing.

## Decisions

- 2026-12-26 — **Nodegraphs appear as nested Groups, not flattened into a backdrop (user):** closer to the source and tidier for large materials. It makes this milestone a prerequisite of M1080 - USDEditMaterial Node.
- 2026-12-26 — **Follows the kernel network's Group (cat-plan):** typed connectors, port order and rename handling already exist there and users already know them.
- 2026-12-26 — **File inputs for all targets and retyping from inside are in this milestone (user):** found as limits of P1.T2; added as P1.T4.
