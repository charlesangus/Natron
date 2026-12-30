# M1166 - Material Graph Names And Layout

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time; the loader's naming and layout code needs reading first.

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
