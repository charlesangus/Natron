# M1198 - GeoMaskByGeometry Fast Winding Number

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Follow-up from the PR #912 review of M1113 - Geometry Mask Nodes (finding 2). GeoMaskByGeometry's inside/outside test evaluates the exact winding number per polygon per point (Engine/Geo/GeoWindingNumber.h), which is O(points × polygons). A hierarchical (fast) winding number shifts values near zero, and the Surface mode's w > 0 test depends on exactly those, so this needs a tolerance design plus a bench before switching.

Blocked on: F48 - Scatter Toolkit batch 1 (PR #912) merging into feature/f48-scatter-toolkit, since this changes code that lands there.
