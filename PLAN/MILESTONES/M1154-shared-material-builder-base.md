# M1154 - Shared Material Builder Base

**Status:** stub (follow-up from F67 - Material Editing review, PR #876 finding 6)

**Goal:** USDMaterialBuilder and USDEditMaterial share one base for what both do, instead of duplicating the Check Renderer forwards (knobChanged branch, onNetworkEdited, onKnobsLoaded, refreshRendererCheck) and the graph Viewer wiring.

**Context:** the Check Renderer logic itself is already shared in `RendererCheck`; what is left is per-node forwarding in `Engine/Nodes/Scene/USDMaterialBuilder.cpp` and `Engine/Nodes/Scene/USDEditMaterial.cpp`. Worth doing only if a common base also removes other duplication between the two nodes.
