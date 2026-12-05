# M407 - Particle Collisions

Particles collide with geometry through signed-distance VDBs, as Houdini's static objects do. `PopCollide` takes collision geometry, converts it with M418 - VDB Conversion Ops' `VDBFromPolygons` path to an SDF (cached per frame for deforming colliders, with collider velocity), and applies bounce, friction, stick or kill responses, writing hit attributes. A ground plane needs no VDB.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. M418 - VDB Conversion Ops is done on main, and the F19 branch already carries main, so no F22 wait applies.

## Scope

**In:**
- `PopCollide` with a Collision Geometry input (polygons or an SDF VDB primitive; a second input like `PopSource`'s Source; a VDB primitive's grid is used directly, skipping conversion), a voxel-size knob, and a ground-plane option.
- Responses per collider: Bounce (restitution), Slide (friction), Stick, Kill.
- Hit attributes: `hitnum`, `hittime`, `hitpos`, `hitN`, `hitv`, written on the hit substep, as in POPs. They are point attributes under the `GeoParticles` naming convention, not bookkeeping, so they export to USD by design; detail-level carried state uses a `__` prefix.
- Collision runs inside the solver body as a swept test that predicts the end-of-step position from `v`, `force/mass*dt` and the solver's integrator (`ParticleSolverEnd::getIntegrator`); there is no post-integrate hook in `ParticleSolverEnd`.
- Deforming colliders: one SDF per frame, interpolated at substep time, plus collider velocity from point motion so moving objects push particles.
- Continuous collision: substep-swept SDF test (march along the step) to avoid tunnelling through thin walls at the chosen voxel size.

**Out:**
- Mesh BVH ray-cast collisions (user chose VDB SDF).
- Particle-particle collisions beyond `PopInteract` (M406 - Particle Forces And Wrangle).
- GPU collisions (M409 - Particle GPU Path).

**Edge cases:**
- Open (non-watertight) collision meshes: SDF built as an unsigned narrow band (`unsignedDistanceField`, `exteriorBand`, `interiorBand` in `GeoPolygonsToSdfParams`); documented.
- Particles starting inside a collider: pushed out along the gradient on the first substep.
- Voxel size much larger than particle spacing: info message suggesting a smaller size.
- Collider with no polygons: no-op with an info message.
- Stick: particle follows the collider's surface velocity until released by a wrangle clearing `stuck`.

**Assumptions:**
- Native C++ node, not a `GeoWrangle` with `volumesample`/`volumegradient` (decided: native).
- No CPU SDF sampler API exists today: build one on `openvdb::tools::GridSampler`/`BoxSampler` over the float grid from `GeoVDB.h`, with gradients from `tools::Gradient`. The kernel `volumesample`/`volumegradient` builtins (`GeoVolumeKernelBinding.cpp`) are a kernel-side path only.
- Name trap: `GeoSdfData` and `GeoSdfFileFormat` in `Engine/Nodes/Geometry` are USD Sdf, not signed-distance fields; the new files use `GeoSdfCollide` / `PopCollide`.
- M405's `PopSource` deforming-source interpolation is a model for the two-frame collider cooks, not shared code.
- Unconfirmed: SDF lookups use OpenVDB's `BoxSampler` on the CPU; M409 - Particle GPU Path ports them through NanoVDB.

## Phase 407.1: Collisions

- [ ] M407.P1.T1 — `PopCollide` against an SDF and a ground plane
  - files: `Engine/Nodes/Particles/PopCollide.{h,cpp,reg.inc}`, `Engine/Geo/GeoSdfCollide.{h,cpp}`, `Tests/Native/PopCollide_Test.cpp`
  - approach: Build an SDF grid from the collision input via `geoPolygonsToSdf(const GeoDetail&, const GeoPolygonsToSdfParams&, ...)` (`Engine/Geo/GeoVDBConvert.h`; default grid name `surface`), or use a VDB primitive's grid directly; cached by the collider's detail hash. Per substep, for each particle: predict the end-of-step position from `v`, `force/mass*dt` and the solver's integrator, march from the current to the predicted `P` in steps ≤ half the voxel size, on sign change locate the hit, reflect `v` by restitution and friction about `hitN`, or stick/kill; write hit attributes. Ground plane is analytic.
  - verify: `PopCollide_Test`: a falling particle bounces off a box SDF to the restitution-predicted height; a fast particle does not tunnel through a 1-voxel wall; kill removes it; hit attributes are set on the hit substep only.
  - size: L
- [ ] M407.P1.T2 — Deforming colliders with velocity
  - files: `Engine/Nodes/Particles/PopCollide.{h,cpp}`, `Engine/Geo/GeoSdfCollide.{h,cpp}`, `Tests/Native/PopCollide_Test.cpp`
  - approach: Build SDFs at the floor and ceil frames (two collider cooks, since the solver's `loop.*` context carries the frame), interpolate the distance at substep time, and rasterise collider point velocity (from `v` or finite differences of `P`) into a velocity grid so responses are relative to the collider's motion.
  - verify: `PopCollide_Test`: a moving plane pushes resting particles along at its speed; a rotating box flings particles tangentially.
  - size: L

## Phase 407.2: Proof

- [ ] M407.P2.T1 — GUI check and docs
  - files: `Tests/gui/m407_pop_collide.py`, `Engine/Nodes/Particles/docs/PopCollide.md`
  - approach: Particles pouring onto an animated sphere over a ground plane; check playback, and that a `GeoWrangle` colouring particles by `hitnum` shows hits on the sphere and ground.
  - verify: the script passes under Xvfb; a screenshot sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PopCollide_Test`; `Tests/gui/m407_pop_collide.py` passes under Xvfb.

## Decisions

- 2026-12-05 — **Dependency and ordering resolved:** M418 is done on main and the F19 branch carries main; collision is body-only (swept end-of-step prediction with the solver's integrator), with no post-integrate hook in `ParticleSolverEnd`.
- 2026-11-12 — **Collisions through VDB SDFs (user, /cat-plan grill),** not a mesh BVH: robust, fast, GPU-portable via NanoVDB, as Houdini's static objects. This makes F19 - Particles wait for F22 - Native VDB to land.
- 2026-11-12 — **Bounce, slide, stick and kill responses with hit attributes (user).**

Shared design: `PLAN/DECISIONS/2026-11-12-geometry-simulation-expansion.md`.
