# M1167 - Material Viewer Light Rotation And Shader Ball

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time; the shader view's viewer interaction and its preview geometry need reading first.

F67 - Material Editing UAT feedback (user, 2026-12-29), on the material/shader node viewer from M1084 - Material Node Viewing:
- Click-drag in the material viewer should rotate the scene lighting (the dome/environment) around the subject, so the material can be inspected from different light directions.
- Improve the shader ball. Refer to the ASWF Standard Shader Ball (`.local/StandardShaderBall`, `standard_shader_ball_scene.usda`; never copy it or ship its assets): match its features — a base and a sphere-like subject with an inset/cut-away showing a different curvature and the interior, thin parts that show transmission and subsurface, areas that show displacement and texture scale, a reference ground with a pattern — with our own geometry. Check its licence and README for what may be learned from it.

## Scope

**In:**
- Drag to rotate the lighting in the material viewer (the camera stays put); a way to reset it.
- A new built-in shader ball with the reference's features, used by the shader view's ball option.
- Tests for the rotation's effect on the preview and for the new ball's presence; screenshots to the user before sign-off.

**Out:**
- Copying the ASWF ball's geometry, textures or layout.
