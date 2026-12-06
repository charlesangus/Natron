# M803 - Native Geometry Hover Bounds

Hovering a native-geometry prim in the scene viewer draws no bounds box. The hover code (`Implementation::resolveHoverBound`, `Gui/SceneViewport.cpp` ~4682-4728) measures the prim with a `UsdGeomBBoxCache` on the `UsdStage`, and since the M624 - Native Geometry Viewer Cutover native geometry is served by `GeoSceneIndex` and absent from that stage, so `GetPrimAtPath` finds nothing. Commit ec25b4289d added `servedGeometryRange(const GeoSceneIndex&, const SdfPath&)` (~8020) for framing; hover uses it the same way. Found while checking the F41 - Native Geometry Scene Index branch.

## Scope

**In:**
- Hover bounds for prims the scene index serves, drawn as the same box segments (`sceneHoverBoxSegments`) as for staged prims.
- A GUI script checking the drawn box against `geoDetailBounds`.

**Out:**
- Selection-bounds or other highlight drawing: unchanged.
- Hover for volumes served by the scene index (M802 - Native Geometry Viewer Volumes).

**Edge cases:**
- A hovered path both staged and served: the box is the union of the staged and served ranges, as framing computes it; served prims are not on the stage, so nothing is counted twice.
- An empty served range: no box, as for an empty staged range.

**Assumptions:**
- `servedGeometryRange` can be called from `resolveHoverBound`'s thread (the one holding `stageMutex`); T1 checks its locking against `GeoSceneIndex`'s and moves the call if not.

## Phase 803.1: Hover uses the served range

- [x] M803.P1.T1 — Measure served prims for the hover box
  - files: `Gui/SceneViewport.cpp` (`resolveHoverBound` ~4682-4728, `servedGeometryRange` ~8020, its callers ~8147 and ~8156, `HoverBound` cache key ~1530)
  - approach: when the stage has no prim at the hovered path (or it measures empty) and `geoSceneIndex` is set, take the range from `servedGeometryRange(*geoSceneIndex, SdfPath(path))` and build the segments with `sceneHoverBoxSegments`. `servedGeometryRange` is defined below `resolveHoverBound`; add a forward declaration or move it above rather than duplicating it. Add the scene index's edit count (whatever counter framing or the paint path uses to detect geometry changes) to the `HoverBound` cache key so an edit re-resolves the box.
  - verify: `Tests/gui/m803_native_hover_bounds.py` (model on an existing hover script under `Tests/gui/`) hovers a native sphere and reads the drawn hover segments; they equal `geoDetailBounds` of the sphere's detail within 1e-4; a staged-USD prim's hover box is unchanged.
  - size: M

- [x] M803.P1.T2 — Re-resolve the hover box when served geometry changes
  - files: `Gui/SceneViewport.cpp` (`resolveHoverBound` cache check ~4695-4699)
  - approach: with the cache key from M803.P1.T1, edit the sphere's radius while hovered and confirm the box follows. Fix the key if it does not. If M803.P1.T1's test already proves this, say so and drop this task.
  - verify: extend `Tests/gui/m803_native_hover_bounds.py`: after the radius edit the drawn box matches the new `geoDetailBounds`.
  - size: M

**Verification gate:** `m803_native_hover_bounds` passes on the remote GUI gate and the existing hover GUI scripts still pass.
- 2026-12-06 (review round 1, PR #579, Claude opus): 1 major, 3 minor and 2 nit findings, all fixed. Hover now unions the staged and served ranges as `computeFrameBounds` does; the old edge-case wording misread framing. The script proves the staged branch measured the box, using a stale 1.5 radius against a staged radius of 1.0, and checks that hovering empty space draws no box. A staged ancestor holding the served prefix cannot be built in a GUI script, because the index always has the root prefix. T2 is covered by T1's radius-edit section.
- 2026-12-06 (natron-executor-4): the user approved the three hover screenshots; PR #579 merged into F41.
