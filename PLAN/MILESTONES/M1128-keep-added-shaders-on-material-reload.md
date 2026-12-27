# M1128 - Keep Added Shaders On Material Reload

**Status:** stub (follow-up from M1080 - USDEditMaterial Node review, PR #860 finding 0)

**Goal:** Pressing Load again on a `USDEditMaterial` keeps shader nodes the user added inside a loaded Group (nodegraph), with their values and links, instead of reporting them as dropped edits.

**Context:** M1080 keeps value, link and deletion edits across a reload, and top-level added shaders. Nodes added *inside* a loaded Group are rebuilt away because the Group is recreated from the stage. Bringing them back means serialising each added node, recreating it in the new Group (nested graphs included) and reconnecting its links by source prim/property. Code: `Engine/Nodes/Scene/USDEditMaterial.cpp` (reload merge), `Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.cpp`.
