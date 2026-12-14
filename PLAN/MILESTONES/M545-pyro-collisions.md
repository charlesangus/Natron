# M545 - Pyro Collisions

`PyroSolver`'s Collision tab and Advanced collision controls: colliders from an SDF VDB or polygons (through M418 - VDB Conversion Ops' `GeoVDBConvert`), moving and deforming colliders with velocity, ground planes, a collision mask and collision correction, feeding M541 - Pyro Advection And Pressure's solid boundary.

Member of F35 - Pyro: branches off and merges into `feature/f35-pyro` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers. Shared design: `PLAN/DECISIONS/2026-11-22-vdb-pyro-solver.md`.

## Scope

**In:**
- Limit Collision Range: Limit Collision Range, Range Type, Frame, Collision Frame Range, Cycle Length.
- Source Collision: Collision Type (each reference option, including SDF + Volume Velocity), Collision Voxel Size, Collision Offset, Velocity Scale, Collision SDF, Velocity Volume, Use Deforming Geometry.
- Ground Planes: X, Y and Z Ground Plane (Open, Closed Below, Closed Above), each at a coordinate.
- Advanced Collision Mask: Build Collision Mask, Bandwidth, Use Point Velocity For Collisions, Use Volume Velocity For Collisions, Collide With Non-SDF. Collision Correction: Correct Collisions, Fields To Correct.
- The Collision field guide (M543 - Pyro Fields And Combustion) shows the mask.

**Out:**
- Height Field ground planes: native geometry has no heightfield primitive (see Decisions).
- Two-way coupling that moves the collider (none), and with it Feedback Scale and IOP Iterations (see Decisions).

**Edge cases:**
- Polygon colliders: converted per frame (or once, with a static frame) at the collision voxel size; open meshes get an unsigned band, as M418 does.
- Deforming geometry: collider velocity from point `v`, or from point motion between frames when `v` is absent.
- Smoke inside a collider: Correct Collisions resets the listed fields to their background there; with it off, the fields are left as they are, and the pressure solve still keeps flow out of the collider.

## Phase 545.1: Colliders

- [x] M545.P1.T1 — Collider library
  - files: `Engine/Geo/Pyro/PyroCollision.{h,cpp}`, `Tests/Native/PyroCollision_Test.cpp`
  - approach:
    - A `PyroColliderFrame` per collision type:
      - geometry through F19's `geoBuildSdfField` and `geoBuildSdfVelocity` (`GeoSdfCollide.h:81,151`), with point velocity from `geoColliderPointVelocities` (`:139`, from `v` or P differences); open meshes get the unsigned shell;
      - a first VDB taken as the SDF;
      - SDF + Volume Velocity from named grids;
      - volume velocity as −Δd/Δt·∇d;
      - fog volumes through `geoFogToSdf` at 0.5 when Collide With Non-SDF is on.
    - `pyroRasterizeCollision` writes the `collision` SDF and the `collisionvel` velocity into active tiles only, within Bandwidth, applying Collision Offset and Velocity Scale. Each voxel is computed from its world position, so the result is the same for any tile layout. It follows the cache pattern of `ParticleCollide.cpp:509-547`.
  - verify: gtest checks that two tile layouts give the same voxels; that Offset dilates by its distance; that an open mesh gives a shell; and that a moving sphere's `collisionvel` matches its motion.
  - size: L
- [x] M545.P1.T2 — Collisions in the step
  - files: `Engine/Geo/Pyro/PyroStep.{h,cpp}`, `Engine/Geo/Pyro/PyroPressure.cpp`, `Engine/Geo/Pyro/PyroCollision.cpp`, `Engine/Gpu/Kernels/pyro_collision.{slang,cmake}`, `Tests/Native/PyroCollision_Test.cpp`
  - approach:
    - A `hooks.collision` host stage runs after resize (`PyroStep.cpp:329-337`), and a collider forces the host stage in the `:317` condition. It writes host fields, because the GPU pressure, viscosity and hourglass systems read solids from the host field (`PyroPressureGpu.cpp:1032`, `PyroProject.cpp:129,769`).
    - Resolve the solid field indices and the ground-plane walls at `:353-357`. The walls use `PyroMultigridWalls` (`PyroPressure.h:74-97`): one closed side at the plane's coordinate, the other side open.
    - Pressure reads the `collision` SDF as a solid fraction, clamp(0.5 − d/h) at `PyroPressure.cpp:1394-1397,1452`, with `collisionvel` as the solid velocity.
    - Correct Collisions adds a stage after advection (`:416` CPU; `:384` GPU, in the same record context) that resets the listed fields to their background where d < 0. The GPU path is one dispatch per field: no early returns in helpers, no variable-index array fills in loops, `-fp-mode precise`.
  - verify: gtest checks that smoke flows around a static sphere and never enters it; that a moving sphere pushes smoke; and that a Y ground plane closed below keeps smoke above it. A correction test resets density inside a collider, and leaves it when correction is off. CPU/GPU parity holds at 1e-4 relative with a floor, and the test returns early without a GPU runtime.
  - size: L
- [x] M545.P1.T3 — Collision page and wiring
  - files: `Engine/Nodes/Pyro/PyroSolver.{h,cpp}`, `Engine/Nodes/Pyro/PyroGuides.cpp`, `Engine/Nodes/Pyro/docs/PyroSolver.md`, `Tests/Native/PyroSolver_Test.cpp`
  - approach:
    - A Collision page after Sourcing (`PyroSolver.cpp:304-328`) with Limit Collision Range, Source Collision and Ground Planes groups, plus Advanced Collision Mask and Collision Correction groups on the same page.
    - Script names are prefixed so they don't clash (`PyroSolver.h:93-96`): `collisionRangeType`, `collisionFrame`, `collisionFrameRange`, `collisionCycleLength`, `collisionVelocityScale`, `collisionBandwidth`, and so on. Each ground plane gets a mode and a coordinate.
    - `readCollisionSettings`. Input 1 is read like `readVolumes` (`:2640-2662`) at frame h−1 and h, picking its frame with `pyroSourceFrame`. Colliders are cached per collision frame in the solver's resident state; with Use Deforming Geometry off, a collider is built once.
    - Fix the three "no collision field is simulated" strings (`PyroGuides.cpp:204-205`, `PyroSolver.cpp:1546`, `docs/PyroSolver.md:160`) and the "not used yet" input doc. Collider notes (voxel estimate, open mesh, missing named grid) join the per-frame notes at `:3443-3456`. The Output page keeps `collision` and `collisionvel` out of the export unless they are asked for.
  - verify: gtest checks that knob labels match their script names; that a solve with no collider gives the same result as before; that a collider changes it; and that the Collision guide shows the mask.
  - size: M

## Phase 545.2: Proof

- [x] M545.P2.T1 — GUI check: smoke around a collider
  - files: `Tests/gui/m545_pyro_collision.py`
  - approach: based on `Tests/gui/m542_pyro_smoke.py`. A plume rising around a sphere collider over a Y ground plane, with the Collision guide on.
  - verify: the script passes under Xvfb; screenshots are sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PyroCollision_Test` and `PyroSolver_Test`; `Tests/gui/m545_pyro_collision.py` passes under Xvfb, along with the other Pyro GUI checks.

## Decisions

- 2026-11-22 — **Height Field ground plane dropped (/cat-plan):** native geometry has no heightfield primitive; revisit if one is added.
- 2026-12-09 — **Feedback Scale and IOP Iterations left out (user):**
  - Colliders are one-way: smoke never moves them.
  - The pressure solve enforces them exactly in one pass, so neither control would do anything.
  - The docs say so. Two-way coupling can bring Feedback Scale back later with real behaviour.
- 2026-12-09 — **Freshness re-plan at claim (PM, from an opus consultant's check):**
  - The solid boundary already exists in pressure, as a solid fraction and solid velocity on CPU and GPU, and in walls. M545 builds the fields that feed it.
  - Colliders are built with F19's SDF collider helpers.
  - Correction resets the listed fields inside colliders, as the reference does; the push-out and mass test are dropped.
  - Ground planes are Open, Closed Below or Closed Above at a coordinate, as in the reference, through the multigrid walls.
  - Knob script names are prefixed to avoid clashes.
- 2026-12-13 — **F35 - Pyro resumed (user):** M545 unblocked and back to `doing`; re-gate ffdfb93115 (`--ctest-regex Pyro --appimage --gui Tests/gui/m545_pyro_collision.py`), then review and PR into `feature/f35-pyro`. Tasks checked off from the branch: P1.T1 b3adeefa66, P1.T2 7d16a146a3, P1.T3 9369c1c058, P2.T1 64dc854237 (gate fix ffdfb93115).
- 2026-12-13 — **Review round 1 (Codex, PR #655):** 4 findings, all fixed in e1f5af1cbe. The ground-plane fix makes cells past a closed pressure wall stay in the solve as solid (faces closed, velocity 0) instead of being dropped, so a plane inside the active region cannot leak velocity; a closed plane snaps to the nearest velocity face.
- 2026-12-13 — **Collision guide GUI check (g5 49178666363):** reconnecting the same collider restores the earlier hashes, so frames came from the engine geometry cache and the solver (which drops other hashes' series on a hash change) held no frame 24 for the guide. Product behaviour kept (the message and tooltip cover it); the script now resets the simulation after reconnecting (b818f16489).
