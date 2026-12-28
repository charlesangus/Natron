# M1153 - Shader View Placeholder Parity

**Status:** stub (follow-up from F67 - Material Editing review, PR #876 finding 5)

**Goal:** In a shader view, a node loaded by USDEditMaterial draws the same as it renders in the scene, including nodes Check Renderer marks as placeholders.

**Context:** the shader view authors loaded nodes fresh into its own stage, so `authorPlaceholderOutput` (`Engine/Nodes/Scene/Shaders/ShaderAuthoring.cpp` ~770) can't find the placeholder prims that exist only in the input scene, and the swatch differs from the render. Fixing it means either copying the placeholder prims from the input scene into the view's stage, or passing a view flag through the shared authoring code used by both builders and USDEditMaterial.
