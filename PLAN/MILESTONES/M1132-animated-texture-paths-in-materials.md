# M1132 - Animated Texture Paths In Materials

**Status:** stub (follow-up from M1084 - Material Node Viewing review, PR #863 finding 4)

**Goal:** A shader node's file knob that changes over time (an expression or `####` frame pattern) follows the timeline, in the authored material and in the shader view.

**Context:** shared shader authoring writes `KnobFile` values as constants (`ShaderAuthoring::authorKnobValue`), so a material's texture path is the current frame's path only. The shader view memoizes its layer over the project frame range (`Engine/Nodes/Scene/Shaders/ShaderView.cpp` ~1006), so animated filenames never change there either. Fixing it means authoring time samples (or a per-frame layer key) for file knobs that vary, in `ShaderAuthoring.cpp` and the shader view layer cache, for builders, Groups and `USDEditMaterial` alike.
