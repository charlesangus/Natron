# M923 - Pyro Ground Plane And Collider Fixes

Three follow-ups from M545 - Pyro Collisions' review (PR #655, e1f5af1cbe; inbox 2026-12-13T19:10:00Z), for F35 - Pyro / E22 - Simulation And Solvers. The code is on `feature/f35-pyro` (M545 merged there), under `Engine/Geo/Pyro/`.

1. **Closed ground planes snap to the nearest velocity face.** `pyroGroundPlaneWalls` (`Engine/Geo/Pyro/PyroCollision.cpp` ~891-929) closes `lo = floor(index) + 1` for Closed Below and `hi = ceil(index)` for Closed Above, so a plane at index 3.2 makes cell 3 (70% fluid) fully solid and overrides the SDF's partial face written by `pyroApplyGroundPlanes` (~860).
2. **Velocity faces past a plane are not reset in tiles with no scalar tile.** Advection near the floor can sample tangential velocity from below the plane. Pre-existing, not a pressure leak.
3. **No test rejects a scalar VDB under the collider velocity name.** `vectorGridOf` (`PyroCollision.cpp` ~291) returns null for a non-vector grid, and `buildVelocity` (~470-515) then notes "The collision input has no vector VDB named ...", but nothing tests it.

## Scope

**In:**
- Close only cells wholly past the plane in `pyroGroundPlaneWalls`: `lo = floor(index + 0.5)` for Closed Below, mirrored for Closed Above, so the rasterised SDF (`pyroApplyGroundPlanes`) handles the cut cell. The inbox notes it leaks at most one cell where no scalar tile exists. P1.T1 measures that leak, and keeps the old snapping for faces in tiles with no scalar tile if the leak is visible (an open question for the implementer, answered in the PR).
- Reset velocity faces past a plane to zero (the plane's normal and tangential components) in velocity tiles that have no scalar tile, in the same step that closes the walls (`PyroStep.cpp` ~344-411 and the velocity-tile iteration, `forEachVelocityTile`). Check `pyroApplyGroundPlanes`, which iterates scalar tiles only (`forEachTile`), and extend it or add a pass.
- A test that a scalar VDB under the collider velocity name is rejected: the note is posted and no velocity is read from it (a scalar grid is never converted into a diagonal velocity).
- Update the existing ground-plane tests whose expectations assume the snapped face: `GroundPlaneWallsCloseTheNearestFace` (`Tests/Native/PyroCollision_Test.cpp` ~744), `GroundPlaneClosedBelowKeepsSmokeAbove` (~696), `GroundPlaneOnTheActiveRegionEdgeStaysClosed` (~768).

**Out:**
- The GPU path's parity with CPU is kept by the existing `*GpuMatchesCpu` tests; no new GPU feature work, but run them (`StepWithAColliderGpuMatchesCpu` ~948).
- Open ground planes and non-plane colliders.

**Edge cases:**
- A plane exactly on a face (`index` integral): that face closes, as today.
- A plane at index 3.5: no cell is wholly past it beyond cell 4's lower half; the closing starts one face higher than the old snap would.
- A plane outside the active region: the walls stay closed at the region edge (existing test ~768 must keep passing).
- Fractional planes in all three axes with several planes closed at once.

**Assumptions:**
- Pressure's `PyroMultigridWalls` takes integer face indices only, so a partial wall is not representable and the cut cell must come from the solid SDF (`solidDistanceField`), as the inbox proposes.

## Phase 923.1: Ground plane and collider fixes

- [x] M923.P1.T1 — Close only cells wholly past the plane
  - files: `Engine/Geo/Pyro/PyroCollision.cpp` (`pyroGroundPlaneWalls`), `Tests/Native/PyroCollision_Test.cpp`
  - approach: change the two rounding lines as above, with a comment on why the cut cell is left to the SDF. Update the three tests named in Scope to the new faces. Add a test with a plane at index 3.2 on a smoke column: the cut cell's face is not fully solid (the pressure solve sees the SDF's partial face), and the total mass above the plane is conserved to the test's existing tolerance.
  - verify: the PyroCollision and PyroPressure tests pass. The bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`.
  - size: M

- [x] M923.P1.T2 — Reset velocity faces past a plane where no scalar tile exists
  - files: `Engine/Geo/Pyro/PyroCollision.cpp` (`pyroApplyGroundPlanes` ~860 or a new `pyroClearVelocityPastPlanes`), `Engine/Geo/Pyro/PyroStep.cpp` (~375, ~411), `Engine/Geo/Pyro/PyroCollision.h`, the GPU counterpart if the plane application is mirrored there (`Engine/Gpu/Kernels/`, grep for `groundPlane`)
  - approach: iterate velocity tiles (`forEachVelocityTile`) as well as scalar tiles; for each velocity face whose world position is past a closed plane (the face index at or beyond the wall written by P1.T1), set its velocity to zero. Keep the CPU and GPU results identical.
  - verify: new test: a velocity tile with no scalar tile beside a floor, seeded with tangential velocity below the plane; after a step the faces past the plane are zero and smoke above the plane advects as before. `StepWithAColliderGpuMatchesCpu` still passes.
  - size: M

- [x] M923.P1.T3 — Test: a scalar VDB under the velocity name is rejected
  - files: `Tests/Native/PyroCollision_Test.cpp` (beside `MissingNamedGridIsANote` ~440)
  - approach: build a collider geometry with a float VDB named as `settings.velocityName` with `type = PyroCollisionType::eSdfVolumeVelocity`; rasterise; check the note text, and that the collision velocity field is all zero (no diagonal velocity).
  - verify: the test passes against current code (it documents existing behaviour).
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests`, covering `ctest -R 'PyroCollision|PyroPressure|PyroProject|PyroSolver'`, GPU parity tests included where the runner has a GPU.

## Decisions

- 2026-12-13 — From M545's review; no user decision. The planner default follows the reviewer's proposal (close only wholly-past cells, `lo = floor(index + 0.5)`).
- 2dda58a8f5 (not yet compiled): P1.T1–T3. Open question answered: half-snap per plane, falling back to the old snap when the cut cell is not covered by an active scalar tile (walls are one integer per axis, so the choice can't be per tile). P1.T2 sits in the projection velocity update rather than pyroApplyGroundPlanes: a face between two vacuum cells with weight 0 (only a closed wall makes one) takes its fixed flux 0; CPU PyroPressure.cpp and GPU pyro_pressure.slang alike, since ground planes are host-built and both paths share the weights. Gate 1 running.
- Gate 1 (run 51617137852): ctest 1764/1764 incl. all new ground-plane tests and StepWithAColliderGpuMatchesCpu. Draft PR #802; review round 1 running.
