# M287 - Utility Renderer Displacement

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Texture-driven displacement in Natron Utility: UsdPreviewSurface's `displacement` input (and
a scalar or vector displacement texture) applied to refined subdivision meshes along the limit
normal, with displaced bounds, recomputed normals and motion-blur support.

Blocked on: elaboration at claim time. M289 - Utility Adaptive Subdivision is done, so elaboration picks the dicing path from its outcome. Go-ahead given (user, 2026-12-30): build it as part of F57 - Utility Renderer Batch.

Acceptance sketch:
- A displacement-mapped subdivided plane renders the displaced silhouette on both backends.
- Displacement bounds are padded so no displaced geometry is clipped.
- Deforming displaced meshes motion-blur correctly.
