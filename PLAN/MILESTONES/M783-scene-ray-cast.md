# M783 - Scene Ray Cast

An Engine service that casts rays against a composed USD stage and returns what they hit. It is used by M786 - Drop To Surface, M584 - Layout Instance Painting and its brushes, and M796 - USDConstraint Point On Surface. Viewer hover and snapping use Hydra picking instead (M785 - Viewer Surface Snapping). The user chose both paths (2026-12-05): CPU here, Hydra in the viewer.

Code (origin/main, 2026-12-05):
- `Engine/Geo/GeoBVH.{h,cpp}`: `GeoBVH::forDetail`, `intersect` (~:96), `intersectAll` (~:105), `intersectFarthest` (~:115) over a `GeoDetail`. `GeoRay` (`Engine/Nodes/Geometry/GeoRay.cpp`, `RayResult` ~:60) is the in-tree caller to copy from.
- Stage → geometry: `Engine/Nodes/Geometry/GeoUsdConvert.{h,cpp}` (the USDToGeo direction) converts `UsdGeomMesh` into a `GeoDetail`.
- Instancers: `UsdGeomPointInstancer::ComputeInstanceTransformsAtTime`; native instances share a prototype (`UsdPrim::GetPrototype`).

## Scope

**In:**
- `SceneRayCaster` (`Engine/Scene/SceneRayCaster.{h,cpp}`), built from a `UsdStageRefPtr`, a time code and a `CollisionPurpose` (Default / Render / Proxy).
  - Render means `render` purpose geometry, falling back to `proxy` when a prim has only proxy geometry. Proxy is the reverse. Default means `default` purpose plus render.
- Queries:
  - `intersect(ray, filter)` returns the nearest hit. `intersectAll(ray, filter)` returns every hit.
  - `closestPoint(point, filter)` is used by M796.
  - A hit carries the prim path, the instance index (−1 when not instanced), the instancer path, the world point, the geometric and shading normal, the face index, barycentrics and UV when present.
  - The filter takes include and exclude path sets plus a flag to skip instances of a given instancer, so a brush never hits what it is painting unless asked to.
- Acceleration:
  - One world-space bounds tree over prims (and over instances, through the instancer transforms).
  - One `GeoBVH` per mesh, in object space, built lazily the first time a ray reaches its bounds and shared by every instance of the same prototype.
  - Rays are transformed into object space per instance.
- Caching: a caster is keyed on the stage identity, the time code and the purpose, and memoised. A stage edit or a time change builds a new top-level tree and reuses every per-mesh BVH whose points did not change (keyed by prim path plus a digest of the points attribute value).
- Only loaded prims are hit. Unloaded payloads are never peeked into (project rule: deferred viewer matching).
- Python binding: `NatronEngine.SceneRayCaster`, used by GUI test scripts.

**Out:**
- Hydra or GPU picking: that is M785 - Viewer Surface Snapping.
- Curves, points and volumes as hit targets: no milestone. Meshes only. Subdivision surfaces are hit on the control cage.
- Rigid-body collision: M587 - Physics Drop Layout.

**Edge cases:**
- A mesh with no faces, or a prim with no loaded geometry: skipped.
- Time-varying points: the per-mesh BVH is rebuilt for that frame only (the digest differs).
- An instancer with `invisibleIds` or `inactiveIds`: those instances are skipped.
- Nested instancing (an instancer whose prototypes contain instancers): the transforms are composed recursively.

**Assumptions:**
- Unconfirmed: the per-prototype BVH sharing keeps memory proportional to the number of unique prototypes, not instances, on a forest-scale stage.

## Phase 783.1: Ray caster

- [ ] M783.P1.T1 — Mesh BVH cache and top-level tree
  - files: `Engine/Scene/SceneRayCaster.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/SceneRayCaster_Test.cpp` (new)
  - approach: Walk `UsdPrimRange` over the loaded, active, imageable prims and apply the purpose rule. For each mesh, convert it through the existing USD→Geo mesh path to a `GeoDetail` (lazily, behind a bounds test) and build `GeoBVH::forDetail`. Build the top-level BVH over world bounds (`UsdGeomBBoxCache`), and expand PointInstancer and native instances into entries that point at a shared prototype BVH plus a matrix. Implement `intersect`, `intersectAll` and `closestPoint` with path and instancer filters.
  - verify: gtests on in-memory stages. A ray down onto a ground plane hits at y=0 with normal +Y. A ray onto a 1000-instance PointInstancer of cubes returns the right instance index and instancer path. An `invisibleIds` instance is skipped. An unloaded payload is not hit. A proxy-only prim is hit under Render purpose.
  - size: L
- [ ] M783.P1.T2 — Memoisation, digests and binding
  - files: `Engine/Scene/SceneRayCaster.{h,cpp}`, `Engine/PySide/` typesystem and wrapper sources for `SceneRayCaster`, `Tests/SceneRayCaster_Test.cpp`, `Tests/python/` (a binding test)
  - approach: Add a process-wide cache keyed on (stage, time, purpose) and a per-mesh BVH cache keyed on prim path plus a digest of the points value, so a time change on an animated stage only rebuilds the animated meshes. Expose `intersect` and `closestPoint` to Python with a plain hit struct.
  - verify: gtest. Two casts at the same time reuse every BVH (a counter). Moving to the next frame on a stage with one animated mesh rebuilds exactly one. A Python test casts a ray and reads the prim path and instance index.
  - size: M

**Verification gate:** CI green. Release gate green with `SceneRayCaster_Test` and the Python binding test passing. A timing line is reported in the PR body: building and casting 10k rays on the Island scene (`.local`), cold and warm.

## Decisions
- 2026-12-05 — CPU BVH for headless placement, plus Hydra picking for viewer hover and snapping (user, grill).
- 2026-12-05 — Collision purpose is a per-node choice (Default / Render / Proxy) on every node that casts rays (user, grill).
- 2026-12-05 — Ships on its own, not in F50 - Set Dressing Tools: M792 - Instance Overlap Removal and M793 - USD Scatter Instances (outside the Feature) need it, and M584 - Layout Instance Painting needs M792, so membership would deadlock the Feature (planner).
- 2026-12-14 — Code lives in `Engine/Nodes/Scene/` (auto-globbed), not `Engine/Scene/` (doesn't exist). Top-level `Engine/` TUs build under the restricted Python API, and pxr headers don't compile there. The Python wrapper header `Engine/PySceneRayCaster.h` is pxr-free (implementer).
- 2026-12-14 — Python takes the stage as a `UsdUtils.StageCache` id (`cache.Insert(stage).ToLongInt()`), because the Python API exposes no USD types (implementer).
- 2026-12-14 — Purpose rule: every purpose includes `default` geometry. Render uses proxy only where a prim's parent has no render mesh; Proxy is the reverse. Guide geometry and invisible prims are never hit. A hit inside nested instancers reports the outermost instancer (implementer).
