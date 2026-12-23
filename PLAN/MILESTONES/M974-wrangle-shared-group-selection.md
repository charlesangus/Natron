# M974 - Wrangle Shared Group Selection

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Move `GeoWrangle` and `GeoKernelGraph` onto `GeoGroupKnobs` from M633 - Shared Geometry Group Selection (`Engine/Nodes/Geometry/GeoGroupKnobs.{h,cpp}`, `Engine/Geo/GeoGroupSelection.{h,cpp}`). User decision (2026-12-21, recorded in M633's Decisions): their Group becomes a pattern, and an unknown name selects nothing, like every other geometry node.

Blocked on: elaboration at claim time. M483 - Particle Kernel Graph Node, which changed the same node files, and M633 are both merged.

Acceptance sketch:
- The Group knob on both nodes takes a pattern; an unknown name selects nothing. Their tests are updated for that.
- `Tests/Native/GeoGroupNodes_Test.cpp`'s parametrised cases cover both nodes and every node moved in M633. Today they cover only Transform, AttribCreate, Peak and Delete (PR #743 review finding).
