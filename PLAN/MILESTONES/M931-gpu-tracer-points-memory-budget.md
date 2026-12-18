# M931 - GPU Tracer Points Memory Budget

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

Deferred review finding (low) from M852 - Utility Renderer Points (PR #654, comment 4868025326), filed 2026-12-14.

The GPU tracer's `entry.points` (a host copy of each point's centre and radius, duplicating the shade table's rows) is not counted in the GPU memory budget checked in `GpuTracer::updateScene`. Either count it in the budget, or read the shade table instead of keeping a copy. `entry.boxes` staging is already released after the build.

Acceptance sketch:
- The memory budget in `GpuTracer::updateScene` accounts for every host and device copy of the point data, or the copy no longer exists.

## Scope

**In:**
- Counting `entry.points` in the budget, or removing it by reading the shade table.
- A test that a scene near the budget is accepted or refused consistently with the real footprint.

**Out:**
- Changing the `entry.boxes` staging: already released after the build.
