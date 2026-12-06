# M817 - PopCollide 2D Mode Collisions

Nothing tests PopCollide with the particle solver in 2D mode: `Tests/Native/PopCollide_Test.cpp` always steps without the planar flag. `GeoParticles::step` (`Engine/Geo/GeoParticles.cpp` ~396) calls `flatten()` after `integrate()` in 2D mode, so a z from a collision response is cleared within the substep. But a 3D SDF collider whose normals have a z component could still skew the in-plane response before that happens. This milestone adds a test of a 2D-mode particle stream hitting a z-oblique collider, and fixes the response (project the normal into the plane in 2D mode) if the test fails. Found while merging M407 - Particle Collisions into M412 - 2D Image Particles.

## Scope

**In:**
- A PopCollide test with the solver's `space` knob set to 2D.
- If it fails, a fix in the collision response in `Engine/Geo/GeoSdfCollide.cpp` that projects the normal into the z = 0 plane in 2D mode.

**Out:**
- 3D-mode collision behaviour: unchanged.
- Other particle nodes' 2D behaviour (M412 - 2D Image Particles).

**Edge cases:**
- A normal that projects to zero length (surface facing straight along z): the particle's in-plane velocity is unchanged rather than NaN.
- Bounce, slide (friction) and stick responses all use the projected normal; Kill is unaffected.

**Assumptions:**
- The collision step does not know the solver's space today; the fix may need to pass a planar flag through `PopCollide` from the enclosing `ParticleSolverEnd` (`kParticleSolverEndParamSpace`, `getSpace()`), the way `solverIntegrator()` is read (`PopCollide.cpp` ~428). If the test passes without a fix, the fix task is dropped.

## Phase 817.1: Test

- [ ] M817.P1.T1 — Test 2D-mode collisions against a z-oblique collider
  - files: `Tests/Native/PopCollide_Test.cpp` (fixture `PopCollideTest`, `fallingOnto` ~345, `SolverBouncesOffGroundPlane` ~961 as the model), `Engine/Nodes/Particles/ParticleSolverEnd.h` (`kParticleSolverEndParamSpace`), `Engine/Geo/GeoParticles.h` (`eGeoParticleSpace2D`)
  - approach: build a solver chain like `fallingOnto`, set the end node's space choice to 2D (as `Tests/Native/ParticleSolver2D_Test.cpp` ~240 does), and give it a collider whose surface is oblique in z (a plane or box rotated about the x axis by about 30 degrees, with the particle starting at z = 0 and moving in the xy plane). Pull several frames; assert P.z and v.z are 0 at every frame, and that the in-plane bounce and slide equal the reflection and tangent computed from the normal projected into the xy plane (with the restitution and friction used), within a loose float tolerance. Use only the old gtest API (`TEST_F`, `ASSERT_TRUE(ptr != NULL)`); no `GTEST_SKIP`.
  - verify: the new test builds and runs; record whether it passes or fails in the commit message. It must be a real assertion on the in-plane response, not only on z being zero.
  - size: M

## Phase 817.2: Fix if needed

- [ ] M817.P2.T1 — Project collision normals into the plane in 2D mode (only if M817.P1.T1 fails)
  - files: `Engine/Geo/GeoSdfCollide.cpp` (response code near ~741 and the normal read), `Engine/Geo/GeoSdfCollide.h`, `Engine/Nodes/Particles/PopCollide.cpp` (~428-433, ~538-541 where the step is set up)
  - approach: if M817.P1.T1 passes, this task is unnecessary: check it off with a note that no change was needed and stop. Otherwise add a planar flag to the collide step parameters, set it from the enclosing solver's space, and project the normal onto z = 0 and renormalise before the bounce, slide and stick responses; leave a zero-length projection as no response change. Include the flag in the node's hash (as `solverIntegrator()` is) so a space change re-simulates.
  - verify: `PopCollideTest` passes in full including the M817.P1.T1 test, and a 3D-mode test is unchanged; `HashFollowsSolverIntegrator`'s sibling check shows the hash changes with the space knob.
  - size: M

**Verification gate:** `ctest -R PopCollide` passes with the 2D-mode test included, and `ParticleSolver2D_Test` still passes.

## Decisions

- 2026-12-06 — **Done during F19 - Particles' ship, before UAT (user); starts after M409 - Particle GPU Path merges:** M409 ports `geoSdfCollide` to the GPU (`Engine/Gpu/Kernels/popcollide.slang`, `PopCollide::recordGpu`), and both touch PopCollide's step setup. If M817.P2.T1 changes the response, the GPU kernel gets the same projection, and the 2D test also runs through `ParticleSolverGpu_Test`'s collide parity helpers.
