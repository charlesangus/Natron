# M792 - Instance Overlap Removal

Clarisse's per-instance collision detection. A shared Engine helper tests instance bounds for overlap and either removes the losers or pushes instances apart. Two nodes expose it: GeoInstanceOverlap works on points before GeoCopyToPoints, and USDInstanceOverlap works on a PointInstancer. M584 - Layout Instance Painting and M793 - USD Scatter Instances call the helper directly.

Code (origin/main, 2026-12-05):
- Point conventions: `orient`, `pscale`, `scale`, variant/piece attributes as consumed by `Engine/Nodes/Geometry/GeoCopyToPoints.cpp` (M680 - CopyToPoints 2.0 Parity).
- Surface re-projection for Push: `Engine/Geo/GeoBVH.h` (`intersect`, closest point) for geometry, and M783 - Scene Ray Cast for USD.

## Scope

**In:**
- `InstanceOverlap` helper (`Engine/Geo/InstanceOverlap.{h,cpp}`). Each instance is a prototype shape plus a transform. Shapes:
  - Oriented Box: prototype bounds × orient/scale, separating-axis test. This is the default.
  - Sphere: bounding sphere × max scale.
  - Footprint: a circle in the plane normal to the up axis, ignoring height (canopy spacing).
  - Convex Hull: a per-prototype hull, GJK test.
- A uniform-grid broad phase sized from the largest shape, O(n) for even densities.
- Modes:
  - Remove: keep in priority order (Priority: Random by Seed / Attribute, ascending or descending, e.g. `pscale` so big trees win), drop overlapping instances.
  - Push: iterative relaxation that separates overlapping pairs along their contact normal, re-projected onto the surface input when given. Instances still overlapping after Iterations are removed or kept, per Leftover Action.
- Shared knobs:
  - Shape (`shape`), Padding (`padding`, world units).
  - Up Axis (`upAxis`), for Footprint.
  - Mode (`mode`), Priority (`priority`), Priority Attribute (`priorityAttribute`), Seed (`seed`).
  - Iterations (`iterations`), Leftover Action (`leftoverAction`: Remove, Keep).
  - Output Group (`outputGroup`, a point group of removed or moved instances instead of deleting, for debugging).
- GeoInstanceOverlap: input 0 is points; inputs 1..n are prototype geometry, matched by a `variant`/`piece` attribute index (as CopyToPoints matches them). Optional surface input for Push.
- USDInstanceOverlap (USD Edit submenu): Instancer pattern; prototype bounds come from the stage (`UsdGeomBBoxCache` per prototype, at Collision Purpose); Push re-projects through `SceneRayCaster` onto the Collision Pattern. It authors pruned instances (Remove → removes elements, or `invisibleIds` with Hide Instead toggle) and moved `positions`.
- Docs for both nodes. Gtests.

**Out:**
- Instance-versus-static-scene collision (instances penetrating rocks that are not instances): no milestone. Use USDPrune with a bounds test, or M587 - Physics Drop Layout.
- Concave or exact mesh collision: no milestone.

**Edge cases:**
- Prototypes with empty bounds: never collide.
- Identical positions: Push uses a seeded random separation direction.
- Scale 0 instances: never collide.
- Mixed shapes between prototypes: not supported. One Shape per node.

## Phase 792.1: Helper

- [x] M792.P1.T1 — Shapes, broad phase and Remove mode (ea15a9bd8f, milestone/m792-instance-overlap-removal)
  - files: `Engine/Geo/InstanceOverlap.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/InstanceOverlap_Test.cpp` (new)
  - approach: Shape construction per prototype (box, sphere, footprint circle, convex hull via quickhull), narrow-phase tests (SAT for boxes, GJK for hulls, distance for spheres and circles), the grid broad phase, and the greedy keep-by-priority pass.
  - verify: gtests. Two unit boxes 0.9 apart overlap and 1.1 apart do not. Rotated boxes are tested by SAT correctly against a brute-force sampled reference. 10k random boxes after Remove have no overlapping pair (brute-force check). Priority by `pscale` descending keeps the largest.
  - size: L
- [x] M792.P1.T2 — Push mode (ea15a9bd8f)
  - files: `Engine/Geo/InstanceOverlap.{h,cpp}`, `Tests/InstanceOverlap_Test.cpp`
  - approach: Iterative pairwise separation with a re-projection callback (supplied by the caller), a seeded tie-break direction, and the Leftover Action.
  - verify: gtest. 200 spheres scattered densely on a plane, Push 50 iterations with the plane re-projection: none overlap beyond 1e-4, all stay on the plane, and leftovers are reported.
  - size: M

## Phase 792.2: Nodes

- [x] M792.P2.T1 — GeoInstanceOverlap (d422475cfa)
  - files: `Engine/Nodes/Geometry/GeoInstanceOverlap.{h,cpp,reg.inc}` (new), `Engine/Nodes/Geometry/docs/GeoInstanceOverlap.md` (new), `Engine/CMakeLists.txt`, `Tests/GeoInstanceOverlap_Test.cpp` (new)
  - approach: Knobs as listed. Read the prototype inputs, match variants as GeoCopyToPoints does, run the helper, then delete points or write a group. Push uses `GeoBVH` on the optional surface input.
  - verify: gtest. A GeoScatter of 1000 points with random `pscale` plus two box prototypes, Remove mode: GeoCopyToPoints of the result has no intersecting boxes.
  - size: M
- [x] M792.P2.T2 — USDInstanceOverlap (d422475cfa)
  - files: `Engine/Nodes/Scene/USDInstanceOverlap.{h,cpp,reg.inc}` (new), `Engine/Nodes/Scene/docs/USDInstanceOverlap.md` (new), `Engine/CMakeLists.txt`, `Tests/USDInstanceOverlap_Test.cpp` (new)
  - approach: Knobs as listed plus Instancer, Collision Pattern, Collision Purpose and Hide Instead. Prototype bounds come from `UsdGeomBBoxCache`. Push re-projects through `SceneRayCaster`. It authors pruned or moved arrays in its own layer.
  - verify: gtest. A 500-instance instancer of overlapping cubes: after Remove no pair overlaps. With Hide Instead, `invisibleIds` holds the losers.
  - size: M

**Verification gate:** CI green. Release gate green with all four test binaries passing. A screenshot of scattered rocks before and after is shared.

## Decisions
- 2026-12-05 — Oriented box by default, plus sphere, footprint and convex hull shapes (user, grill).
- 2026-12-05 — Remove or Push modes (user, grill).
- 2026-12-05 — Both geometry and USD nodes over one shared helper (user, grill).
- 2026-12-24 — Helper API: Shape and Up Axis are constructor arguments (shapes built once); Instance takes a general 3x3 linear part plus `fromOrientScale`; Push ignores priority and moves pairs apart equally; hull push depth is approximate (face normals + centre direction), not exact minimum depth.
- 2026-12-24 — Nodes: GeoInstanceOverlap inputs are Points 0, Surface 1, Prototypes 2..17 (variant, else piece, picks the n-th connected prototype input). USDInstanceOverlap solves once at the project range's first frame and applies the result to every time sample by id; hidden/inactive instances never collide; Remove on an instancer without ids writes ids of the kept instances; mismatched array lengths are an error; Output Group is a per-instance int primvar; each selected instancer is solved separately.
- 2026-12-24 — Push on a Collision Pattern separates instances within the surface's tangent plane; the re-projection callback returns the surface normal with the position (works on slopes/terrain). Gate 3 showed the 3D minimum-translation push lifts flat rocks off the ground and re-projection undoes it (105 of 375 pairs left).
- 2026-12-24 — Screenshots approved (user).
- 2026-12-24 — Shipped: PR #797 squash-merged into feature/f50-set-dressing-tools as c9b750b2be (gate 4 green, PR CI 51700459619 green).
