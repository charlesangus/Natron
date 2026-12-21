# M977 - Stage Variable Paths In USDReference

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Let file knobs on scene nodes take a USD variable expression, such as `"./${LOOK}.usda"` in backticks. M565 - USDConfigureLayer Node adds Stage Variables and keeps expressions intact in USDWrite. Two gaps were found there by reading the code:

- USDReference's File knob puts the working directory in front of a typed expression (`anchorAssetPath`).
- `getFileLayerClosure` treats an expression as a literal path, so files reached through one are probably not tracked for reload.

Blocked on: M565 - USDConfigureLayer Node merging, and F38 - Scene Authoring And Lighting landing, unless this row is tagged into F38.

Acceptance sketch:
- A USDReference whose File is an expression follows the Stage Variables set on the scene.
- Reload picks up a changed file that is reached through an expression.
