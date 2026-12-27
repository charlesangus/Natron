# M1125 - Storm MaterialX Default Texcoords

**Status:** stub (follow-up from M1084 - Material Node Viewing)

**Goal:** MaterialX patterns that leave their texcoord input to the nodedef's `defaultgeomprop="UV0"` render with real UVs in the Storm 3D viewport, not with st = 0.

**Context:** Storm only supplies `st` to a MaterialX network that contains an explicit texcoord node, so a checkerboard or noise relying on the default reads zero and draws flat. M1084 works around it for the shader view only, by wiring those inputs to an `ND_texcoord_vector2/3` shader (`connectDefaultTexcoords` in `Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.cpp`). The 3D viewport's Storm materials, authored by `USDMaterialBuilder` and read from assets, still hit it. Decide whether to apply the same rewrite in a scene index ahead of Storm (so asset materials are covered too) or at authoring.
