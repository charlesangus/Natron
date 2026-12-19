# M482 - Geometry VOP Node

The first kernel-target network. `GeoKernelGraph` is a `NetworkBuilder` (M351 - Shader Graph Presentation) in the geometry graph. It is the graph twin of `GeoWrangle` from M360 - Geometry Kernel Language. The network generates kernel-language source and runs through the existing front end and runner on `GeoKernelBinding` (`PLAN/DECISIONS/2026-11-17-generic-port-networks.md`). This milestone also lands the context-neutral kernel node library and code generator, which M483 - Particle VOP Node, M485 - Image VOP Node and M488 - Channel Operators And Channel VOP reuse.

Acceptance sketch:
- A GeoKernelGraph that binds `P`, adds noise scaled by a Parameter node and exports `P` matches the equivalent `GeoWrangle` snippet bit-for-bit.
- A wiring or type error shows on the offending node, and "View Code" shows the generated snippet with that node's lines highlighted.
- Parameter nodes appear on the GeoKernelGraph's panel and can be animated.

Code facts found at elaboration (main 72675b236c):
- GeoWrangle is a `NativeEffectBase` (`Engine/Nodes/Geometry/GeoWrangle.h`) while `NetworkBuilder` is a `NodeGroup` (`Engine/Nodes/Network/NetworkBuilder.h:43`), so GeoWrangle's cook (compile cache, abort, GPU fallback, errors; `GeoWrangle.cpp:433-630`) is extracted into a shared helper first.
- `NodeGroup::getNInputs()` is final (`Engine/NodeGroup.h:405`): Source and Second are Input nodes inside the network, as in USDMaterialBuilder.
- Input port types come only from the layout (`NetworkNode.h:300-310`); only outputs vary per node. Polymorphic operators need a small network-core hook.
- `PortTypeClass` has no vector2/vector4/matrix classes (`PortDescriptor.h:35`); those go through Custom. No `kernel` target is registered yet.
- The kernel language already has the noise family, `fit`/`lerp`/`smooth`, `if`/`for`/`while`/`foreach`, matrix types (`Engine/Kernel/KernelParser.cpp`) and `ch*`/`chramp` (`GeoKernelBinding.h`).
- Engine `Nodes/**` and `Tests/{Network,Native}/*_Test.cpp` are globbed; only the manifest resource list (`Engine/CMakeLists.txt:232-245`) needs editing.

## Scope

**In:**
- Kernel node specs in the generic manifest schema (M350 - Shader Manifest And Nodes), with `targets: [kernel]` and a code template per node.
- Generic operators: arithmetic, trig, vector and matrix ops, Compare, Two Way Switch, noise family, Ramp, Constant.
- Bind and Bind Export (read and write an `@attr`), Global (context globals from the binding, e.g. `@ptnum`, `@Frame`), and Parameter (a container knob read through `ch()`).
- Structure nodes: Snippet (inline kernel source), Subnet (nesting the same container class), If block and For/While loop blocks.
- A code generator: topological emission into kernel source, a line-to-node map, compile errors routed to nodes, and a "View Code" panel.
- The `GeoKernelGraph` node: run over points, primitives, vertices or detail, as GeoWrangle does; second-input reads.

**Out:**
- Particle, image and channel contexts: M483 - Particle VOP Node, M485 - Image VOP Node, M488 - Channel Operators And Channel VOP.
- Lowering generic nodes into renderer shaders: never (decision 2026-11-17-generic-port-networks).
- The GPU path beyond what M408 - Kernel Language GPU Backend gives GeoWrangle: none. Generated source takes the same path.

**Edge cases:**
- Cycles in the wiring: refused by the existing cycle check.
- An unconnected required input: the node's default value is emitted.
- A Snippet whose code fails to compile: the error lands on the Snippet node with its own line number.
- Two Bind Exports of one attribute: the later one in topological order wins, and the node warns.

**Assumptions:**
- Unconfirmed: the node names `GeoKernelGraph` and `PopVOP`.
- Codegen plus compile stays under about 1 ms per edit (M360's front end compiles in about 0.1 ms). Printed by a test, never asserted (no timing gates).

## Phase 482.1: Kernel target and node library

- [x] M482.P1.T1 — Register the `kernel` port target
  - size: M
  - files: Engine/Nodes/Network/Kernel/KernelPortTypes.h, Engine/Nodes/Network/Kernel/KernelPortTypes.cpp (new), Engine/AppManager.cpp, Tests/Network/KernelPortTypes_Test.cpp (new)
  - approach: Mirror `registerShaderPortTypeTables()` (`Engine/Nodes/Scene/Shaders/ShaderManifest.cpp:1040-1075`) in a new `registerKernelPortTypes()`: `registerPortTypeTable("kernel", …)` mapping float→Float, int→Int, vector→Vector3, string→String, vector2/vector4/matrix3/matrix→Custom; `registerNetworkTargetColor`, `registerNetworkTargetLabel("kernel","Kernel")`; `registerPortConversions` with int→float, float/int→vector, vector↔vector4. Kernel ports are `varying` (diamond) except Parameter/Constant outputs. Call it from `AppManager::loadBuiltinNodePlugins` next to the shader registration (~2343).
  - verify: gtest `KernelPortTypes*`: `canConnectPorts` allows int→float and float→vector, refuses string→float and matrix→vector, and refuses a kernel node into a `cycles` port.
- [x] M482.P1.T2 — Let a network node's input port types follow its knobs
  - size: M
  - files: Engine/Nodes/Network/NetworkNode.h, Engine/Nodes/Network/NetworkNode.cpp, Tests/Network/NetworkNodeSignature_Test.cpp (new)
  - approach: Add a virtual input-type hook next to `getOutputPorts()`/`hasVaryingOutputs()` (NetworkNode.h:275-296). `getInputPortDescriptor`/`getPortDescriptors` read it, and `checkConnection` uses it. Emit the existing `outputsChanged` signal (or a sibling) so `PortNodeGui` redraws. Existing connections that no longer type-check stay connected and are reported by `checkConnection`. Shaders keep the layout default.
  - verify: gtest `NetworkNodeSignature*` with a test layout registered through `NetworkNode::addLayout` and a `buildEffect` subclass: switching its signature knob changes the input `type`/`typeClass` and the result of `checkConnection`. `ShaderNode*` and `PortDescriptor*` stay green.
- [x] M482.P1.T3 — Kernel manifest loader and the `KernelNode` class
  - size: L
  - files: Engine/Nodes/Network/Kernel/KernelNodeLibrary.{h,cpp}, Engine/Nodes/Network/Kernel/KernelNode.{h,cpp}, Engine/Nodes/Network/Kernel/manifest/kernel.json, Engine/Nodes/Network/Kernel/manifest/kernel_layout.json (all new), Engine/CMakeLists.txt (qrc block like :232-245, prefix `/Kernel`), Engine/AppManager.cpp, Tests/Network/KernelNodeLibrary_Test.cpp (new)
  - approach: Build layouts with `parseShaderManifest` (renderer `kernel`) so the schema stays M350's. A second pass reads kernel-only fields into a `KernelNodeSpec` keyed by plug-in ID: `signatures` (named type sets) and `code` (a template per signature, `$in`/`$out` placeholders). Register plug-ins like `registerBuiltinShaderPlugins()`, under `Kernel/<category>` with `targets:["kernel"]`. `KernelNode` is the layout's `buildEffect`; it adds a `signature` choice ("Signature") feeding the T2 hook and `hasVaryingOutputs()`, and follows the upstream type when an input is connected (mirror `ShaderParameter::followPipeInput`). Labels from `shaderLabelFromScriptName`. Seed set: Add, Multiply, Constant.
  - verify: gtest `KernelNodeLibrary*`: the seed nodes register with target `kernel`, appear in a kernel builder's `hostsPlugin` but not USDMaterialBuilder's, Constant's output type follows Signature, and a malformed template is reported at layout build.
- [x] M482.P1.T4 — Fill in the generic operator set
  - size: M
  - files: Engine/Nodes/Network/Kernel/manifest/kernel.json, Engine/Nodes/Network/Kernel/manifest/kernel_layout.json, Tests/Network/KernelNodeLibrary_Test.cpp
  - approach: Operator families mapping to existing kernel builtins only (KernelParser.cpp), no new language features. Arithmetic: Add, Subtract, Multiply, Divide, Negate, Abs, Modulo, Power, Min, Max, Clamp, Fit, Lerp, Smooth, Floor, Ceil, Round. Trig: Sin, Cos, Tan, Asin, Acos, Atan2. Vector: Dot, Cross, Length, Normalize, Distance, Vector To Float, Float To Vector. Matrix: Make Transform, Multiply Matrix, Invert, Ident. Logic: Compare (equal, less, …), Two Way Switch. Noise, one node each: noise, snoise, onoise, anoise, pnoise, vnoise/wnoise, xnoise, curlnoise, flownoise. Constant: the full signature list. Defaults and inputs follow the VOP reference docs under `.local/docs/houdini/nodes/vop/`. Ramp has a Parametric knob `ramp` whose template reads `chramp` on a node-scoped parameter (registered by P3.T1). Labels are readable script names; no tooltip names another product.
  - verify: gtest `KernelNodeLibrary*.EveryTemplateCompiles`: every node × signature, wrapped with default literals into a one-line snippet, compiles with `kernelCompile` on `GeoKernelBinding(eGeoAttribClassPoint)` (INSTANTIATE_TEST_CASE_P, no GTEST_SKIP).

## Phase 482.2: GeoKernelGraph container and context nodes

- [x] M482.P2.T1 — Extract the geometry kernel cook out of GeoWrangle
  - size: M
  - files: Engine/Nodes/Geometry/GeoKernelCook.{h,cpp} (new), Engine/Nodes/Geometry/GeoWrangle.{h,cpp}
  - approach: Pure refactor into a helper keyed by `(source, runOver, parameters)` that both node kinds own: the compile cache (`GeoWrangle::compile`, :433-461), the run options (`setupKernel`, :463-497: frame, time, timeInc from `loop.dt`, group) and the run (`renderGeometry`, :543-630: abort lambda with edit generation, GPU placement/rejection memo, CPU-fallback info message). GeoWrangle and ParticleWrangle (`kernelSetup`) keep their behaviour exactly.
  - verify: gtest `GeoWrangle*:GeoWrangleParams*:GeoKernelRunner*:ParticleWrangle*` and `GeoWrangleGpu*` unchanged and green.
- [x] M482.P2.T2 — `KernelContext` seam and the GeoKernelGraph node shell
  - size: M
  - files: Engine/Nodes/Network/Kernel/KernelContext.h (new), Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp} (new), Engine/AppManager.cpp, Tests/Native/GeoKernelGraph_Test.cpp (new)
  - approach: `KernelContext` is the abstract per-context description M483/M485/M488 implement: binding factory (`std::unique_ptr<KernelBinding>`), builtin global names and types, standard attributes the Global and Output nodes offer (geometry: P, N, Cd, v, force, id; OpInput handles 0/1). `GeoKernelGraph : NetworkBuilder` with targets `{"kernel"}`, registered like USDMaterialBuilder (AppManager.cpp:2329-2330) under `PLUGIN_GROUP_GEOMETRY_SCRIPT`; geometry in and out. Knobs mirror GeoWrangle's: `runOver` "Run Over" (same option ids and tooltips), `group` "Group" (ignored for Detail). `populateNewGraph` (mirror USDMaterialBuilder.cpp:115-127) creates Input nodes "Source" and "Second", and the Global and Output nodes once T3 exists. Cook is a passthrough for now.
  - verify: gtest `GeoKernelGraph*.Shell`: Source/Second inputs, Run Over/Group with GeoWrangle's options, passthrough output; save/load keeps the inner graph.
- [x] M482.P2.T3 — Global, Output, Bind, Bind Export and Import Attribute nodes
  - size: M
  - files: Engine/Nodes/Network/Kernel/KernelContextNodes.{h,cpp} (new), Engine/Nodes/Network/Kernel/manifest/kernel.json, Engine/Nodes/Geometry/GeoKernelGraph.cpp, Tests/Network/KernelContextNodes_Test.cpp (new)
  - approach: `KernelNode` subclasses whose outputs come from the parent builder's `KernelContext` (`hasVaryingOutputs`). Global: every builtin as an output. Output: `builderResult:true`, inputs from the context's standard attributes, each exported when connected. Bind: name, type, default if missing. Bind Export: name, type, Export choice (Never/Always/When Input Connected), input. Import Attribute: input number, class, name, element — second-input reads via `point()`/`prim()`/`vertex()`/`detail()`. GeoKernelGraph's `populateNewGraph` adds Global and Output.
  - verify: gtest `KernelContextNodes*`: inside a GeoKernelGraph, Global lists `ptnum`, `Frame`, `TimeInc`, `P`…; Output is undeletable and unique (`refusesNewNode`); Bind's output type follows its Type knob.
- [x] M482.P2.T4 — Parameter node, promoted to the GeoKernelGraph panel
  - size: M
  - files: Engine/Nodes/Network/Kernel/KernelParameter.{h,cpp} (new), Engine/Nodes/Geometry/GeoKernelGraph.cpp, Tests/Network/KernelParameter_Test.cpp (new)
  - approach: Mirror `ShaderParameter` (Engine/Nodes/Scene/Shaders/ShaderParameter.h; promotion via builder alias, as `Tests/gui/material_builder_promote.py` exercises). Knobs: `type` "Type" (Float, Int, Toggle, Vector, Color, String, Ramp — what `ch/chf/chi/chv/chs/chramp` read), `parameterName` "Parameter Name", `showOnBuilderPanel` "Show On Builder Panel" (default on), one value knob per type. Names checked with `geoWrangleParameterNameProblem`; a new node's name is unique among the container's Parameters. `KernelParameter::readParameters(builder, time, view)` fills `GeoKernelParameters` from every Parameter's value knob, so animation needs no recompile.
  - verify: gtest `KernelParameter*`: promoted knob appears on GeoKernelGraph as an alias; animating it changes `readParameters` across frames; renaming updates the panel; a clash with Run Over is refused.

## Phase 482.3: Code generation and cook

- [x] M482.P3.T1 — Kernel code generator with a line-to-node map
  - size: L
  - files: Engine/Nodes/Network/Kernel/KernelCodegen.{h,cpp} (new), Tests/Network/KernelCodegen_Test.cpp (new)
  - approach: Input a `NetworkBuilder` plus its `KernelContext`; output `KernelGenResult {source, lineToNode, nodeLines, warnings, nodeParameters}`. Roots: the Output node and every Bind Export (always cooked). Topological order via `getResultUpstreamNodes`-style walks. Unique locals (`<node>_<output>`), templates expanded; unconnected inputs emit the knob value as a literal (an animated literal changes the source key and recompiles). Duplicate Bind Exports: later wins, warning on it. Ramp nodes register node-scoped `eRamp` parameters. Guard against cycles.
  - verify: gtest `KernelCodegen*`: Bind P → noise × Parameter → Bind Export P compiles; an unconnected input emits its default; the duplicate-export warning lands on the later node; `lineToNode` covers every line; generate+compile time over 1000 edits printed, not asserted.
- [x] M482.P3.T2 — GeoKernelGraph cooks its network, with errors routed to nodes
  - size: L
  - files: Engine/Nodes/Geometry/GeoKernelGraph.{h,cpp}, Tests/Native/GeoKernelGraph_Test.cpp
  - approach: `renderGeometry` runs `KernelCodegen` then P2.T1's `GeoKernelCook` with Run Over, Group, Source/Second and `KernelParameter::readParameters` — same behaviour as GeoWrangle (GPU placement and fallback message, abort on edit, `TimeInc`, frame-varying metadata via `geoKernelReadsTime`). Empty network passes through. A compile error's line maps via `lineToNode` to `setPersistentMessage` on that inner node plus a summary on GeoKernelGraph; codegen warnings as warnings. Hash from inner nodes via `NetworkBuilder::appendNodeContentHash`.
  - verify: gtest `GeoKernelGraph*`: bit-for-bit parity with GeoWrangle `@P += noise(@P) * ch("amp");` over all four Run Over values and with a Group; Import Attribute reading Second matches `point(1,"P",@ptnum)`; a type error lands on the offending node; Parameter animation changes output per frame. Fixtures built in code.

## Phase 482.4: Structure nodes

- [x] M482.P4.T1 — Snippet node
  - size: M
  - files: Engine/Nodes/Network/Kernel/KernelStructureNodes.{h,cpp} (new), Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Tests/Network/KernelCodegen_Test.cpp
  - approach: Per the Snippet VOP reference (`.local/docs/houdini/nodes/vop/snippet.md`): multi-line `snippet` "Snippet" knob plus user-editable typed named inputs and outputs (`setPorts`). Codegen wraps it in a `{}` scope, binds inputs to locals, writes outputs back, and records its first line so errors map to the Snippet with a snippet-relative line.
  - verify: gtest `KernelCodegen*.Snippet*`: a working Snippet matches the inline equivalent; a broken one reports on the Snippet with its own line number.
- [x] M482.P4.T2 — If block and For/While loop blocks
  - size: L
  - files: Engine/Nodes/Network/Kernel/KernelStructureNodes.{h,cpp}, Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Tests/Network/KernelCodegen_Test.cpp
  - approach: Begin/End pairs (`.local/docs/houdini/nodes/vop/if.md`, `for.md`, `while.md`). Begin carries the condition, or count and index for For; End carries loop-carried values out. Codegen emits nodes between a pair inside `if (...) {}`, `for (...) {}` or `while (...) {}`, carried values as locals declared before the block. Errors on Begin or End: unmatched pair, node used outside its block, carried type mismatch.
  - verify: gtest `KernelCodegen*.Blocks*`: If, For and While networks each match a hand-written wrangle snippet on a small grid; an unmatched Begin reports on itself.
- [x] M482.P4.T3 — Core hook: non-stock nodes as group inputs
  - size: M
  - files: Engine/EffectInstance.h, Engine/GroupInput.h, Engine/NodeGroup.{h,cpp}, Engine/NodeInputs.cpp, Engine/Node.cpp, Engine/NodeConvert.cpp, Tests/Engine/NodeGroupConnector_Test.cpp (new)
  - approach: Virtuals on `EffectInstance`: `isGroupInputConnector()` (GroupInput true; its `getPluginID` is FINAL), `isGroupInputOptional()`/`isGroupInputMask()`, `getGroupInputOrder()`. Route every GroupInput cast through one helper: NodeGroup.cpp ~1504, 1548 (both `assert(input)` — PR CI runs debug asserts), 1600, 1664, 1708; NodeInputs.cpp ~188, 2045; Node.cpp ~346, 3141, 3499, 11000; NodeConvert.cpp ~851. `notifyNodeActivated` inserts hooked inputs by order key, not activation order, so user-named connectors keep their order across save/load. Stock `PLUGINID_NATRON_INPUT` string checks stay.
  - verify: gtest with a test connector effect: the group gains/loses inputs; input redirection and hash follow it (an edit upstream of a connector changes the group's hash); two connectors named out of alphabetical order keep their order after save/load; stock Group tests stay green. GUI bench (board rule): `tools/bench/gui/run.sh --xvfb` gate preset + `compare.py`, A/B against a fresh main AppImage; result in Decisions.
- [x] M482.P4.T4 — Group node, typed connectors, named ports in connection checks
  - size: L
  - files: Engine/Nodes/Network/NetworkNode.{h,cpp}, Engine/Nodes/Network/NetworkPorts.h (new), Engine/Nodes/Network/Kernel/KernelGroup.{h,cpp} (new), Engine/Nodes/Network/Kernel/KernelNode.cpp, Engine/Nodes/Network/NetworkBuilder.cpp, Engine/PyNode.cpp, Engine/AppManager.cpp, Tests/Network/KernelGroup_Test.cpp (new)
  - approach: `NetworkPorts` interface (`getPorts`, `getOutputPorts`, `findOutput`, `getInputPortDescriptor`, targets, `get/setOutputForInput`, `canConnectPort`/`connectPort`) implemented by NetworkNode and `KernelGroup : NetworkBuilder` (own secret `inputOutputs` knob). Retarget the NetworkNode-upstream assumptions: NetworkNode `checkConnection`, `checkInputConnection`, `onInputChanged` (drops the chosen name today), `canConnectPort`, `checkGroupInputConnection` (refuses non-image today), the casts in NetworkNode/KernelNode, PyNode `networkEffectOf`. Group Input / Group Output are KernelNodes with knobs `portName` "Port Name" and `type` "Type" and a fixed inner port `value`; the Group's ports are its connectors' Port Names. The stock Input is refused inside a Group; connectors are refused outside a Group. Registered with `registerBuilderPlugin` so Groups nest.
  - verify: gtest `KernelGroup*`: Group outputs type-check downstream (int→float passes, string→float refused); a chosen output name survives connect, save/load and paste; Python `setOutputForInput` works on a Group; `ShaderNode*:NetworkNodeSignature*:KernelNodeLibrary*` stay green.
- [x] M482.P4.T5 — Codegen, parameters, hash and errors through Groups
  - size: L
  - files: Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Engine/Nodes/Network/Kernel/KernelParameter.cpp, Engine/Nodes/Network/NetworkBuilder.cpp, Engine/Nodes/Geometry/GeoKernelGraph.cpp, Tests/Network/KernelCodegen_Test.cpp
  - approach: Codegen reads a Group upstream by named output and emits it recursively in its own `{}` scope (connectors bind to outer locals; lines map to inner nodes). Parameters promote to the top provider; `readParameters` recurses. Hash recurses through `appendNodeContentHash`/`appendExtraHashSources`. Error summaries carry the nested path.
  - verify: `KernelCodegen*.Group*`: the P3 parity network wrapped in a nested Group gives identical output; an inner type error lands on the inner node with the path in the summary; editing an inner node changes GeoKernelGraph's hash; a Parameter inside a Group promotes to the top graph and animates.
- [x] M482.P4.T6 — Port renames keep downstream connections
  - size: M
  - files: Engine/Nodes/Network/NetworkNode.cpp, Engine/Nodes/Network/Kernel/KernelStructureNodes.cpp, Engine/Nodes/Network/Kernel/KernelGroup.cpp, Tests/Network/KernelGroup_Test.cpp
  - approach: An old→new rename map applied in `setExtraAttributes`/`applyPorts`/`pruneInputOutputs`: rewrite downstream `inputOutputs` entries that name the renamed output; a renamed input keeps its upstream. Covers Code ports, block carried values and Group Port Names; undoable with the edit.
  - verify: gtest: renaming a Code output, a block value and a Group Output keeps downstream wiring through undo/redo and save/load.
- [x] M482.P4.T7 — Port rows for the Group in the node graph
  - size: M
  - files: Gui/NodeGraph.cpp, Gui/PortListLayout.{h,cpp}, Gui/PortNodeGui.cpp, Gui/Edge.cpp, Tests/gui/kernel_group_ports.py (new)
  - approach: `PortListLayout` holds `NetworkPorts*`; layout-only calls fall back safely for a Group. The Group keeps dive-in; rows redraw on `outputsChanged`.
  - verify: `Tests/gui/kernel_group_ports.py` (helpers from `port_graph_util.py`/`shader_graph_util.py`) in the gate's `--gui` list: a row per connector, an output wired by drag, a mismatched drag refused, the wire kept after renaming a Port Name and after save/reload; 1920x1080 screenshot to the user. GUI bench as in P4.T3.

## Phase 482.5: View Code and GUI

- [x] M482.P5.T1 — View Code panel
  - size: M
  - files: Gui/KernelCodeDialog.{h,cpp} (new), Gui/KnobGuiButton.cpp, Engine/Nodes/Geometry/GeoKernelGraph.cpp
  - approach: GeoKernelGraph gets a `viewCode` "View Code" button and a non-persistent read-only `generatedCode` string knob (readable by scripts). `KnobGuiButton::emitValueChanged` special-cases a kernel builder's View Code like `showRenderDialog` (KnobGuiButton.cpp:232-240) and opens `KernelCodeDialog`: read-only `QPlainTextEdit` with line numbers, `ExtraSelections` highlighting the selected inner node's `nodeLines` and the error line, refreshed on selection or graph change. Fits 1920x1080.
  - verify: covered by P5.T2 (checks `generatedCode` and the highlighted range, screenshot).
- [x] M482.P5.T2 — GeoKernelGraph GUI workflow script
  - size: M
  - files: Tests/gui/geo_kernel_graph_workflow.py (new), Tests/gui/geometry_toolbar_submenus.py
  - approach: Reuse `Tests/gui/shader_graph_util.py` (`create`, `open_graph`, `open_tab_menu`). Create GeoKernelGraph from the geometry toolbar and dive in; Tab lists kernel nodes only, and a USDMaterialBuilder's Tab lists none; wire Global P → Noise × Parameter → Output P and check the panel shows the Parameter; keyframe it and confirm per-frame output differs; make a type mismatch and check the error badge on that node; open View Code and check highlighted lines. Screenshots at 1920x1080. Add GeoKernelGraph to the toolbar expectations.
  - verify: `Tests/gui/geo_kernel_graph_workflow.py` and `Tests/gui/geometry_toolbar_submenus.py` pass under the remote `--gui` run.

**Verification gate:** `tools/ci/remote/build.sh release --tests --appimage --gui "Tests/gui/geo_kernel_graph_workflow.py Tests/gui/geometry_toolbar_submenus.py Tests/gui/shader_graph_tab.py"` green, including `KernelPortTypes*:NetworkNodeSignature*:KernelNodeLibrary*:KernelContextNodes*:KernelParameter*:KernelCodegen*:GeoKernelGraph*` and the unchanged `GeoWrangle*:ParticleWrangle*:ShaderNode*` suites. If the diff touches `Gui/NodeGraph*`, `Gui/NodeGui*` or `Engine/Knob*`, a GUI bench A/B recorded in Decisions. View Code and panel screenshots sent to the user; UAT AppImage with a same-basename steps `.md` covering the acceptance sketch.

## Phase 482.6: UAT round 1 rework

- [x] M482.P6.T1 — Input 0 / Input 1 port nodes and default layout
  - size: L
  - files: Engine/Nodes/Geometry/GeoKernelGraph.cpp, Engine/Nodes/Network/Kernel/KernelContextNodes.{h,cpp}, Engine/Nodes/Network/Kernel/KernelGroup.cpp (connector hook reference), Tests/Network/*, Tests/gui/geo_kernel_graph_workflow.py
  - approach: Replace the stock Input nodes Source/Second with kernel connector nodes through the group-input hook (`isGroupInputConnector`/`getGroupInputOrder`), labelled "Input 0" and "Input 1" (the kernel language's input numbering). Each carries the Context node's output ports (builtins and standard attributes): Input 0 reads the current element, Input 1 the matching element of the second input (as Read From Input at the current element number). The default graph no longer creates a Context node (it stays in Tab). Default nodes get positions: inputs side by side at the top, Output below, sized from the node size like `placeBelow` (Engine/Nodes/Loop/LoopPair.cpp:117).
  - verify: gtests for the input nodes' ports and codegen; GUI script checks the default nodes don't overlap.
- [x] M482.P6.T2 — Knob-or-port inputs like the material graph
  - size: L
  - files: Engine/Nodes/Network/Kernel/manifest/kernel_layout.json (or kernel.json), Engine/Nodes/Scene/Shaders/ShaderManifest.cpp, Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Tests/Network/*
  - approach: Add `key_ports` per kernel node so only the main inputs start as ports (Multiply: input1 port, input2 a knob). Size each input knob from the active signature, not the manifest type. Emit an animated or expression-driven knob as a node-scoped `ch()` read through the Ramp `nodeParameters` path, so animation needs no recompile; static values stay literals.
  - verify: gtests: Multiply by a knob value and by a port; animated knob changes per frame with one compile.
- [x] M482.P6.T3 — Full-control Noise node
  - size: L
  - files: Engine/Kernel/KernelParser.cpp, Engine/Kernel/KernelRunner.cpp, Engine/Nodes/Generator/NoiseCore.h, noisecore.slang (GPU side), Engine/Nodes/Network/Kernel/manifest/kernel.json, Tests/Kernel*, Tests/Network/*
  - approach: Add a kernel-language noise builtin that takes the whole `NoiseCore::NoiseParams` set (type, fractal none/fBm/turbulence/ridged/hybrid, seed, octaves, lacunarity, gain, weighted strength, cellular metric/output/jitter, smoothness, warp type/amount/frequency) on CPU and GPU. Replace the Noise/Perlin/Simplex/Worley/Fractal/Turbulence kernel nodes with one Noise node (vector→float and vector→vector signatures) whose knobs, all promotable to ports, are those controls plus Frequency (vector), Offset (vector) and Amplitude. Curl Noise keeps its own node with the same fractal controls. Every control of the 2D Noise generator that applies is present (a port means every control).
  - verify: gtests: builtin matches NoiseCore output for several types/fractals on CPU; GPU parity where the suite covers it; node codegen.
- [x] M482.P6.T4 — Replace the If block with a conditional write and branch skipping
  - size: L
  - files: Engine/Nodes/Network/Kernel/KernelStructureNodes.{h,cpp}, Engine/Nodes/Network/Kernel/KernelContextNodes.{h,cpp}, Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Tests/Network/*
  - approach: Remove If Begin/End. Write Attribute gets a linkable Condition input (default on) that wraps its write in `if (...)`. The code generator moves nodes that only feed one branch of a Select into `if/else`, so the branch not taken is not computed; View Code line mapping and error routing keep working.
  - verify: gtests: conditional write, and a Select whose branch-only nodes are emitted inside the branch.
- [x] M482.P6.T5 — For/While loops on the existing loop machinery
  - size: L
  - files: Engine/Nodes/Loop/LoopBlock.h, Engine/Nodes/Loop/LoopPair.cpp, Gui/LoopBlockOverlay.{h,cpp}, Gui/GuiApplicationManager.cpp, Engine/Nodes/Network/Kernel/KernelStructureNodes.{h,cpp}, Tests/*
  - approach: Split `LoopBlockEnd` into a light base (`getBlockLoopName`, `getBlockBegins`, `getBlockNameKnob`) used by the overlay, keeping render-only methods on a subclass. Kernel For/While End nodes implement it. Add For Loop and While Loop `LoopPairKind`s so Tab and the menu create a named, placed, coloured Begin/End pair with the same hull as the other loops. Kernel semantics stay (For: count + index; While: condition).
  - verify: gtests for pair creation and codegen; GUI check that the pair is created together and the hull is drawn.

**Verification gate:** same as phase 5, plus the new suites, `NoiseCore*`/kernel noise suites, the loop suites, and GUI screenshots of the default graph, a For loop and the Noise panel sent to the user. GUI bench A/B if `Gui/NodeGraph*`/`Gui/NodeGui*`/`Engine/Knob*` changed.

## Phase 482.7: UAT round 3 fixes

- [x] M482.P7.T1 — Loop pairs laid out left to right, iteration controls on the End node
  - files: Engine/Nodes/Network/Kernel/KernelStructureNodes.cpp/.h, Engine/Nodes/Network/Kernel/KernelCodegen.cpp, Gui (loop-pair creation placement), Tests/Network/KernelCodegen_Test.cpp, Tests/gui/geo_kernel_graph_workflow.py
  - approach: Tab-created For/While Loop pairs place End to the right of Begin (same row), not below. Move the For loop's iteration controls (iterations/start/step) onto the End node, matching the main graph's loop nodes' layout and naming; Begin keeps the iteration output. Update codegen and tests.
  - verify: kernel loop/codegen suites and geo_kernel_graph_workflow.py green in the phase gate
  - size: L
- [x] M482.P7.T2 — Redraw the constant, context, logic and noise kernel icons
  - files: Gui/Resources/Icons/natron/kernel-*.svg, Gui/GuiResources.qrc, Gui/Resources/Icons/SOURCES.txt
  - approach: picks landed — Logic B (fork), Noise A (speckle), Context plug A, Constant square A.
  - verify: user picks from screenshots; toolbar draws the new icons (toolbar_modes / geo_kernel_graph_workflow icon checks)
  - size: M

**Verification gate:** same as phase 6; no further UAT (user, 2026-12-18), icon choices approved from screenshots.

## Decisions
- 2026-12-14 — Elaborated after claim (opus consultant): GeoKernelGraph cannot subclass GeoWrangle, so the cook is extracted first (P2.T1); inputs are inner Input nodes because `NodeGroup::getNInputs` is final; polymorphic operators need an input-type hook in the network core (P1.T2).
- 2026-12-14 — vector↔vector4 conversion left out of P1.T1: conversions are per type class and vector4 is Custom, so either direction would over-allow (vector→matrix) or break the matrix→vector refusal. P1.T2 adds per-type-name conversions to the network core.
- 2026-12-14 — (user) Names move away from borrowed terminology: the container is `GeoKernelGraph` (siblings ParticleKernelGraph, ImageKernelGraph, ChannelKernelGraph). Inner nodes: Bind → Read Attribute, Bind Export → Write Attribute, Import Attribute → Read From Input, Global → Context, Snippet → Code, Two Way Switch → Select, Subnet → Group; blocks are If, For Loop, While Loop. Task text below still uses the old inner-node names as behaviour references; implement under the new names. External docs stay private behaviour references only.
- 2026-12-14 — P1.T4: 44 nodes. Left out until the language or knobs support them: Ramp (needs P3.T1's node-scoped parameters — add it there), snoise/vnoise/flownoise (reserved-unsupported in the kernel language), Compare on vectors, matrix Constants. Make Transform builds the matrix with `set()`/`sin`/`cos` (no `maketransform` builtin). Choice knobs reach templates as their option id string (`$in.operation == "equal"`): P3.T1's generator must emit choice values as string-id literals (or fold the comparison at generation time).
- 2026-12-14 — P2.T3: context nodes emit their own code by overriding `KernelNode::expandCode` (attribute names come from knobs, which `$in` placeholders can't express); the generator declares `$out` locals and calls expandCode uniformly. Read Attribute's "default if missing" is not emitted yet: the kernel binding has no attribute-existence query. P3.T1 resolves it (add an existence builtin to the binding, or a generation-time check against the input's attribute list).
- 2026-12-14 — P3.T1: Read Attribute's default-if-missing is decided at generation time (`KernelGenOptions::attributeExists`, backed by `geoKernelFindsAttribute`), not by a runtime existence builtin: no per-element branch, no GPU fallback; the source changes, and recompiles, only when the attribute appears or disappears. The Ramp node landed; each emitted Parametric knob becomes a node-scoped ramp parameter `<node>.<knob>` in `nodeParameters`, which P3.T2's cook must merge into the run's parameters.
- 2026-12-14 — Graph Input nodes are named Input1/Input2 with labels Source/Second: projects save a group's nodes sorted by script name and a NodeGroup takes its input order from activation order, so names that sort out of input order swap on load. This affects every NodeGroup; filed to the inbox.
- 2026-12-14 — P4.T1: the Code node's ports come from two multi-line knobs (`inputs`, `outputs`, one `<type> <name>` per line); NetworkNode gained a small hook (`setExtraAttributes`/`restoreExtraAttributes`) so a node can have user-named ports that are rebuilt before saved connections load. Renaming a Code output does not yet rewire downstream connections (known gap; P4.T3's Group needs the same, revisit there).
- 2026-12-14 — P4.T2: a block's End pairs with its Begin through a dedicated `begin` input fed by Begin's `block` output (one link type per kind, so mismatched kinds can't connect, and renames don't break pairs). While Loop: Begin's condition decides whether the block runs at all (its inputs come from outside the block, so it can't change between runs); While End's `condition`, computed inside the block, decides each further run. No extra runaway-loop guard: the CPU runner checks for abort every 1024 backward jumps and the GPU path has a jump budget. Confirm the While semantics at UAT.
- 2026-12-14 — (user) Group is built with real typed connector nodes (Group Input / Group Output kernel nodes carrying their own types), not types declared on the Group. This needs a core NodeGroup hook so non-stock nodes can act as group inputs (every GroupInput cast and input redirection in NodeGroup/NodeInputs honours it), builders exposing named output ports to downstream connection/type checks, port rows for the Group in the node graph (PortNodeGui) so its outputs can be wired by hand, and user-port renaming that keeps downstream connections. Touching Engine/NodeGroup* brings in the GUI bench rule. P4.T3 is re-planned accordingly before implementation.
- 2026-12-14 — P4.T3 re-planned into P4.T3–T7 for typed connector nodes. Connectors use a `portName` knob (not the node's script name) and a fixed inner `value` port, so renames touch neither node naming nor inner wiring; the core hook carries an explicit input-order key, which also covers user-named connectors across save/load.
- 2026-12-14 — P4.T3: group inputs carry a persisted secret `inputOrder` key (assigned max+1 on activation, or when a pasted key is taken); inputs insert by key, so a group's input order survives save/load regardless of node names — this also fixes stock Groups (inbox "NodeGroup Input Order Survives Load"). Deleting a middle input now shifts outer connections with their connectors instead of misaligning them and dropping the last. GUI bench still owed (no Docker in this session): run before merge.
- 2026-12-14 — P4.T4: `NetworkPorts` (Engine/Nodes/Network/NetworkPorts.h) is the port interface for NetworkNode and KernelGroup; connection checks, output-name choice and PyNode go through it. NodeGroup's `getInputLabel`/`notifyNodeActivated`/`notifyNodeDeactivated`/`notifyNodeNameChanged` lost FINAL (GUI bench applies). Group is internal-only (not in the Tab menu until P4.T7 lists builders). Duplicate Port Names are not prevented yet (P4.T6).
- 2026-12-14 — P4.T5: a Group is a scope, not a boundary — an exported Write Attribute inside a Group is a root of that Group, and a Group holding one at any depth is a root of the graph around it, so wrapping a network never drops its writes. Parameters inside Groups promote to the top graph's panel. Ramp parameter names carry the Group path.
- 2026-12-14 — A promoted Parameter goes on the graph's User page, as ShaderParameter does in the material graph; the graph's panel opens on Controls (which holds View Code). Confirm at UAT.
- 2026-12-15 — Review round 1 (Claude fallback; Codex run failed): 9 fixed, 1 declined. Nested builders are refused only inside kernel-target graphs; material builders still nest. Gates: m482-g12 (full, 7208a80394's parent ab7ec7e0f6) green apart from main's MoonRay deep failure, m482-g13 (Shader/Kernel/Network suites on 7208a80394) green. GUI bench for the NodeGroup/NodeGraph changes still owed (no Docker on this host).
- 2026-12-15 — (user, UAT round 1) The graph's inputs become port nodes "Input 0" and "Input 1" carrying the context ports; no Context node in the default graph. Noise gets every NoiseCore control (new kernel builtin, CPU and GPU). The If block is replaced by Select plus a Condition on Write Attribute, with branch skipping done now. For/While loops reuse the existing loop pair and hull machinery. Default nodes are laid out, not stacked. Inputs follow the material graph's knob-or-port model.
- 2026-12-15 — P6.T1/T3/T5 done (code: da508e98eb on m482-geometry-vop-node). `fullnoise(p, type, seed, fractal, …)` runs on CPU; GPU form generated from noisecore.slang via slangc at build time (user, 2026-12-15). A group connector with a fixed output kind no longer passes the outer data kind through (Engine/Node.cpp). Open: pasted kernel loop pairs may share a name and colour.
- 2026-12-15 — P6.T2 done (55cb39422d), P6.T4 (ba0d890306), GPU fullnoise (9daf850f97). Animated 2- and 4-component vector knobs stay literals (a number parameter holds at most 3 components). Code nodes and Write Attributes are never moved into a Select branch, since they may write attributes.
- 2026-12-15 — UAT round 1 rework gated: m482-g15 (55cb39422d, full: build, 5 GUI scripts green, AppImage) plus test-only fixes gated by m482-g16/g17 (e5ab9ca385, kernel/network/shader/loop/noise suites green). Round 2 AppImage from 55cb39422d sent with steps.
- 2026-12-15 — Review round 2 (Codex, rework diff): 3 minor, all fixed (509607939d); m482-g18 kernel/network/loop/noise suites green (51/51).
- UAT round 2 (user, 2026-12-18):
  - Default layout: Input 1 directly below Input 0; Output to the right, ~5 node widths away, top-aligned with Input 0.
  - The toolbar mode dropdown must show the kernel graph mode when inside a GeoKernelGraph, not "Universal".
  - Kernel nodes go at the toolbar top level by category (Arithmetic, Constant, ...) with icons, not all behind one entry.
  - For/While loop chevrons: on the right side of the begin node and the left side of the end node, matching the graph's left-to-right flow.
  - For loop must be built like the main graph's loop structures, for familiarity, with a visible iteration/stop control.
- 2026-12-18 — UAT round 2 fixes gated: m482-g19 (169ca6fb2e) — 1443/1443 ctest, 5 GUI scripts green, AppImage; only the "Collect logs" job failed (github.com unreachable from the runner). Round 3 AppImage + steps staged as build/appimages/Natron-m482-geometry-vop-node.{AppImage,md}.
- UAT round 3 (user, 2026-12-18): loop Begin/End created side by side (left/right), not stacked; iterations/start/step controls go on the End node like the other loop nodes; the constant, context, logic and noise icons need redrawing — three options each shown as screenshots, user approves. No further UAT after these.
- Icon picks (user, 2026-12-18): Logic = B (branching fork), Noise = A (speckle). Context: new candidates as a plug (plugs the context in) or a microscope (inspects it). Constant: new candidates as a square.
- Icon picks final (user, 2026-12-18): Context = plug A, Constant = outline square A.
- 2026-12-19 — Phase 7 gated: g20 (9e833ea57f, main merged) 1445/1446 ctest + 6 GUI scripts green; the one failure (stale loop-placement expectation) fixed in 83d712726d and g21 kernel/loop suites 32/32 green. No further review round: the user-directed UAT fixes follow two closed rounds. PR #669 ready.
- 2026-12-19 — GUI bench A/B (gate rule, NodeGraph/NodeGroup diff): local Xvfb runs were too noisy to judge (ops flipped sign between runs; main itself varied ~46%), so per the user it ran on a cloud VM (RTX 3060, run cloud-gpu-20261219T143908Z): main 80c3092f4f vs M482 d1be9f920a, gate preset plus a 5-rep rerun of the flagged ops — 0 regressions in both. duplicate_100@3000 −3.7% (gate) / +9.3% (rerun, within noise); paste_1000@3000 over budget on both sides (main-side). Extra GUI checks after the NodeGraph15/ConnectorCycle conflict resolution (7 shift-drop/tab-cycle/halo scripts, run 50466579854) all green.
- 2026-12-19 — Merged as 182bf19d6d (PR #669) after PR CI green on 39e8fb6990 (main be42d177da, current at merge). The M308 label rename made "label" a reserved knob name; the kernel parameter test now uses "caption".
