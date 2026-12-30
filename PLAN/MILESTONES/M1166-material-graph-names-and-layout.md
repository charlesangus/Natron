# M1166 - Material Graph Names And Layout

F67 - Material Editing UAT feedback (user, 2026-12-29). When a material is opened for editing (USDEditMaterial, `MaterialNetworkLoader`), the graph is hard to read:
- Shader nodes are named after their prim (e.g. "node_029") instead of what they are. Name them by their shader type ("mtlx_layer"); where the prim name carries meaning or a unique name is needed, combine them ("mtlx_layer_node_029").
- Layout: inputs → outputs should always flow left to right where the graph allows it (the user found several places where it was possible but not done), and pipes should cross as little as possible.

## Scope

**In:**
- Node names from the shader id (with the prim name appended only when needed for uniqueness or meaning), in loaded materials and in loaded nodegraph Groups.
- A layered left-to-right layout (longest-path layering, then crossing reduction such as barycentric ordering) for loaded networks, Groups included.
- Tests that check names and that every connection flows left to right in a loaded multi-level network, and a crossing count that does not regress.

**Out:**
- Re-laying out a graph the user has already arranged.

**Edge cases:**
- A name taken by a Parameter, Output or Viewer → `findAvailableNodeName` adds `_N`.
- A namespaced node `ns.node` → `.` becomes `_`; a placeholder with no nodedef → its shader id made script-safe.
- Re-opening a material gives the same names (fixed order). Names are set at load only; user renames are kept.
- A node that reaches no output → its own left-to-right block under the main one.
- A cycle (invalid in USD) → depth-first back-edges are reversed for layering only, so the layout always finishes.
- Groups: each inner graph is laid out on its own; Group Inputs pinned left and Group Outputs right, in port order.
- Authoring a whole loaded network writes prims under the new names (`ShaderAuthoring.cpp` ~1295); in-place edits keep prim identity (`MaterialEditAuthoring.cpp` ~85).

**Assumptions:**
- A loaded node's label stays equal to its script name.

## Phase 1166.1: Names

- [x] M1166.P1.T1 — Name loaded shaders from their nodedef, adding the prim name only when it means something or tells nodes apart
  - files: `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.{h,cpp}`, `Tests/Scene/MaterialNetworkLoader_Test.cpp`, `Tests/gui/usd_edit_material.py`
  - approach: `loadedShaderName(pluginId|shaderId, nodeString, primName)`, exposed in the header for tests. Base = the variant's plug-in ID (`mtlx_<node>`, `MtlxManifest.cpp` ~528-534, `.`→`_`); placeholders use the shader id. The prim name is generic when, lowercased with digits and `_` removed, it is empty, "node", "shader", contained in the node string, or equal to the shader id; otherwise it is appended (`mtlx_dielectric_bsdf_Glossy`). When two or more shaders in a scope share a base, each gets `base_prim` (`mtlx_layer_node_029`). Pass it to `createLoadedNode` (~939, ~948). Groups, connectors and Parameters keep their names. Update `find()` in usd_edit_material.py (~200, ~322, ~361).
  - verify: gtest `NamesShadersByType` on an inline stage (two `ND_layer_vdf` prims `node_029`/`node_030`, an `ND_mix_bsdf` "Mix", a custom id) → `mtlx_layer_node_029`, `mtlx_layer_node_030`, `mtlx_mix`, the placeholder's id; Blender-shape `Glossy` → `mtlx_dielectric_bsdf_Glossy`. Existing loader tests stay green.
  - size: M

## Phase 1166.2: Layered layout

- [x] M1166.P2.T1 — A pure layered layout: longest-path layers, barycentric ordering, crossing count
  - files: `Engine/Nodes/Scene/Shaders/NetworkLayout.{h,cpp}` (new, globbed), `Tests/Scene/NetworkLayout_Test.cpp` (new)
  - approach: input = node sizes, edges (source, target, target port), pinned-left/right sets, gaps. Layer = longest path to a sink (sinks in layer 0, columns grow leftwards); dummy nodes on long edges. Start from a depth-first order from the sinks in port order; up to 8 alternating barycentric sweeps (target side weighted by port index), then adjacent swaps; keep the fewest crossings. Y: stack each layer, pull toward the mean y of downstream neighbours, push overlaps down. X: column width = widest footprint, right edge on the anchor. Expose `crossings(layers)`.
  - verify: gtests: a node shared at depths 1 and 3 → every edge goes leftwards in layer; two crossed disjoint pairs end with 0 crossings (a K2,2 always has one); a chain stays one row; deterministic; no overlaps.
  - size: L
- [x] M1166.P2.T2 — Lay out loaded scopes with NetworkLayout
  - files: `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.cpp` (`layoutScope` ~1669-1792)
  - approach: replace the breadth-first columns (shortest path, which puts a shared node right of its far reader): collect member edges via `getInput`, sizes from `nodeFootprint`, pin Group Inputs left and Group Outputs/the Output right (the Output keeps its place), unreached nodes as their own block below; Viewer handling unchanged.
  - verify: `LaysOutWithoutOverlaps` and the rest of MaterialNetworkLoader_Test pass.
  - size: M
- [x] M1166.P2.T3 — Loader tests: every edge left to right, crossings don't regress
  - files: `Tests/Scene/MaterialNetworkLoader_Test.cpp`
  - approach: an inline multi-level stage (a node shared at depths 1 and 3, a nested Group, two Parameters) that the old layout gets wrong. Per collection (top and each ShaderGroup), source x + width ≤ target x for every input edge; count crossing segments (output right-middle → input left-middle).
  - verify: Blender-shape: all edges left to right, 0 crossings; inline stage: all edges left to right, crossings ≤ a recorded constant.
  - size: M

## Phase 1166.3: GUI check

- [x] M1166.P3.T1 — GUI script: flow and names after loading, plus a graph screenshot
  - files: `Tests/gui/usd_edit_material.py`
  - approach: after the load, every edge in the edit graph and in "NodeGraphs" goes left to right (`getPosition`/`getSize`), `mtlx_mix` exists; grab the node graph (as at ~260) to the run's output dir.
  - verify: passes in the gate; the PNG is in the artifacts.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/usd_edit_material.py Tests/gui/usd_edit_material_marks.py Tests/gui/usd_edit_material_menu.py"` green, then the loaded-material graph screenshots (top level and inside NodeGraphs) to the user and approved before sign-off.

## Decisions

- 2026-12-29 (opus consultant, natron-executor-7) — Naming: base = the MaterialX plug-in ID `mtlx_<nodedef node>` (namespace `.`→`_`), from the nodedef rather than by stripping `ND_`/type suffixes; placeholders use their shader id; the prim name is appended when not generic or when two shaders in a scope share a base; `_N` last. Edits find nodes by source prim, so renaming is safe. Layout: longest-path layering from the sinks, dummy nodes on long edges, barycentric sweeps plus adjacent swaps keeping the fewest crossings, y pulled toward downstream neighbours, columns sized by `nodeFootprint`, Group connectors pinned in port order — breadth-first layering is what put shared nodes right of their readers. The generic-name heuristic is judged at the screenshot sign-off.
- 2026-12-29 (natron-executor-7) — All tasks committed as a9a5240d6e on milestone/m1166-material-graph-names-and-layout, unbuilt. The inline-stage crossing bound (≤2) is a guess the test prints; tighten it from the gate's output. Inside a Group the layout's right edge is x = 0.
- 2026-12-30 (natron-executor-7) — User approved the F67 g3 screenshots (loaded graph names and layout, new shader ball, Cycles light drag before/after).
