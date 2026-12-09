# M855 - Velocity Motion Blur In Cycles

Cycles renders no motion blur for geometry that carries `velocities` but a single `points` sample — notably particles from F19 - Particles, whose counts change per frame so time-sampled points cannot interpolate. HdCycles (fork d3275b3e) only blurs from time-sampled `points` via `GetContributingSampleTimesForInterval` (`src/hydra/util.cpp`); velocity is read only for volumes. NatronUtility already resolves velocities with `HdsiVelocityMotionResolvingSceneIndex` (`Engine/Nodes/Scene/Utility/UtilityRendererPlugin.cpp:179-216`). Found in F19 - Particles UAT round 4 (user, 2026-12-08).

Epic: E9 - USD And 3D. Targets main.

## Scope

**In:**
- Register `HdsiVelocityMotionResolvingSceneIndex` (or the equivalent scene-index plugin registration) for HdCycles so `velocities` (and `accelerations` if present) on Points, Meshes and BasisCurves become sampled motion inside the camera shutter; Cycles' existing point sampling then blurs them. Use the project frame rate for the velocity time scale (check the scene index's fps input; MoonRay's assumed 24 fps is out of scope but note it).
- Geometry → USD: export a point-class 3-component `accel` (or the documented acceleration attribute name) as `accelerations` alongside `velocities`, if trivial; otherwise leave.
- Tests next to `Tests/Scene/USDRenderCyclesMotion_Test.cpp`: a Points prim with `velocities` and one time sample renders blurred (streak length proportional to velocity × shutter) in Cycles; a mesh with `velocities` too; no blur with a closed shutter.

**Out:**
- Camera shutter knobs and the RenderSettings override (M853).
- NatronUtility points (M852).

## Tasks

- [x] M855.P1.T1 — Velocity motion resolving for HdCycles, with tests
  - size: M
  - files: the Cycles render-delegate plugin registration in Engine/Nodes/Scene (find where Utility registers its scene-index plugin), `Tests/Scene/USDRenderCyclesMotion_Test.cpp`
  - verify: ctest `USDRenderCyclesMotion*`; a GUI or render check of a particle system with GeoTrail `v` rendered in Cycles with an open camera shutter.

## Decisions

- 2026-12-08 — Filed from the F19 motion-blur diagnosis; separate from F19 so F19 can ship (user: no more F19 UAT).
- 2026-12-09 — Gate 48231209541 green (velocity tests ran); review round 1 (4 fixed, 1 declined); PR CI green; merged to main as 51dd802782 (#638).
