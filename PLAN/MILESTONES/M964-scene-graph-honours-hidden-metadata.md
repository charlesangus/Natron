# M964 - Scene Graph Honours Hidden Metadata

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-20: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Raised by natron-executor-1, 2026-12-19 (refs M564 - USDConfigurePrim Node). The Scene Graph panel ignores USD `hidden` metadata: `Gui/SceneGraphModel.cpp` and `Gui/SceneGraphPanel.cpp` never read `UsdObject::IsHidden`. USDConfigurePrim's Hidden toggle authors `hidden`, which is meant to hide a prim in scene-graph trees while the viewer still draws it. M564's plan assumed that the panel's hidden filter (M556 - Scene Graph Bulk Commands, M557 - Scene Graph Purpose Column) already read it; check what that filter does read before designing.

Acceptance sketch:
- Prims whose composed `hidden` is true are hidden in the Scene Graph panel (or dimmed), with a "Show Hidden" toggle that shows them again.
- The viewer still draws hidden prims.
- A GUI check: a USDConfigurePrim Hidden edit removes the prim from the panel, and the toggle shows it again.
