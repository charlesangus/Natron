# M406 - Particle Forces And Wrangle

The POP forces and per-substep wrangle for M405 - Particle Solver Core's block. Each force node adds to the `force` accumulator (or edits `v` directly where the POP does) inside the solver body, scaled by an optional attribute and restricted by an optional group, following the matching POP node's behaviour.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b); the Feature's UAT covers it. Epic: E22 - Simulation And Solvers.

## Scope

**In:**
- `PopForce` (gravity and a constant force), `PopWind` (wind velocity with air resistance), `PopDrag`, `PopCurlNoise` (divergence-free curl noise, animated), `PopAttract` (to points or a goal position, by point id or nearest), `PopAxisForce` (vortex/orbit about an axis), `PopSpeedLimit`, `PopInteract` (particle-to-particle separation and attraction with a radius), and `PopWrangle`.
- Every force node: group pattern, a scale attribute, and an on/off. Force nodes only read and write point attributes; they never remove points (the `dead` mechanism and the `+inf` immortal `life` from M405 apply unchanged).
- `PopWrangle`: a thin Particles-menu variant of `GeoWrangle` (a preset or subclass). It runs over points, has the Second input, and starts with a `v@force` snippet. `GeoWrangle` already supplies `@TimeInc`, `@Frame`, `@Time`, `ch()` knobs and the Create Parameters button inside a solver body; `GeoKernelBinding` is not changed.
- Force nodes that take targets (`PopAttract`) are two-input nodes like `PopSource`: the first input is Particles, the second is Targets.

**Out:**
- Collisions (M407 - Particle Collisions).
- GPU execution of these nodes (M409 - Particle GPU Path).
- Fluid-style pressure (none).

**Edge cases:**
- `PopInteract` neighbour search at 1M particles: a uniform hash grid rebuilt per substep; cost recorded in the gate.
- Zero or negative mass: the particle takes no force (matching `GeoParticles`), with a one-time warning.
- Curl noise continuity: sampled at substep time so animated noise doesn't step at frames.
- Attract with no target points: no-op with an info message.
- A wrangle that writes `P` directly: allowed, as in POPs; integration still adds `v*dt` afterwards.
- A wrangle that removes points: expression kills are a wrangle writing `i@dead = 1` (M405's PopKill decision); `GeoParticles::removeDead` removes them. Unverified: whether M360 queues topology edits for wrangles that add or remove points directly; check before the task starts, and prefer `i@dead`.

**Assumptions:**
- Unconfirmed: curl noise reuses the noise library `libs/noise` / M129 - Clean-Sheet Noise Node's kernels for its potential field. Check the existing `curlnoise2d`/`flownoise` kernel builtins (`Engine/Kernel/KernelParser.cpp`) and `GeoAttribNoise` before writing a new potential; a 3D `curlnoise` builtin is unconfirmed.
- Resolved 2026-12-05: `GeoWrangle` already runs in the solver body with `@TimeInc` (= `loop.dt`, in frames, divided by fps) and has Source and Second inputs only; `PopWrangle` is a Particles-menu variant, not a second runner.
- Force nodes reuse the `kGeoParticleAttr*` constants from `Engine/Geo/GeoParticles.h` (`Id`, `Age`, `Life`, `Dead`, `Velocity`, `Force`, `Mass`, `Pscale`); `force` is cleared each substep and `mass` defaults to 1.
- Integration happens in `ParticleSolverEnd` after the body, so a `PopSpeedLimit` in the body clamps `v` before this substep's integrate, not after.

## Phase 406.1: Field forces

- [x] M406.P1.T1 — `PopForce`, `PopWind`, `PopDrag`, `PopSpeedLimit`
  - files: `Engine/Nodes/Particles/PopForce.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopWind.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopDrag.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopSpeedLimit.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopForceCommon.{h,cpp}`, `Tests/Native/PopForces_Test.cpp`
  - approach: A shared base handles group pattern, scale attribute and the page-batched loop that adds to `force` (or limits `v`), using the `GeoParticles` attribute constants rather than redefining them. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`. Wind: `force += airresist * (wind − v)`. Drag: `force −= drag * v`. Speed limit clamps |v| to min/max in the body, so it acts on `v` before this substep's integrate (integration is in `ParticleSolverEnd`).
  - verify: `PopForces_Test` checks each node against hand-computed one-step results, group restriction and scale attribute; wind with air resistance converges `v` to the wind velocity.
  - size: M
- [x] M406.P1.T2 — `PopCurlNoise`, `PopAttract`, `PopAxisForce`
  - files: `Engine/Nodes/Particles/PopCurlNoise.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopAttract.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/PopAxisForce.{h,cpp,reg.inc}`, `Tests/Native/PopForces_Test.cpp`
  - approach: Curl noise as the curl of a 3D vector noise potential (frequency, offset, roughness, animation speed), as a force or a velocity blend. Attract toward a goal point or the Targets input (second input; the first is Particles), matched by `id` or nearest via `GeoPointTree::nearest`. Axis force: orbit, suction and lift about an axis with radial falloff.
  - verify: `PopForces_Test`: curl-noise field divergence is ≈ 0 by finite differences; attract converges particles onto targets; axis force produces circular motion of the expected radius.
  - size: M

## Phase 406.2: Interaction and wrangle

- [x] M406.P2.T1 — `PopInteract`
  - files: `Engine/Nodes/Particles/PopInteract.{h,cpp,reg.inc}`, `Engine/Geo/GeoHashGrid.{h,cpp}`, `Tests/Native/PopInteract_Test.cpp`
  - approach: Per substep, build a uniform hash grid over `P` with cell = interaction radius (check whether `GeoPointTree` radius queries, `GeoPointTree.h:75`, can replace a new grid; if the hash grid stays, M409 mirrors it on the GPU); separation force (repulsion inside `pscale`-scaled radius) and optional attraction band, symmetric so momentum is conserved. Parallel over pages, gather-only (each particle sums its neighbours) for determinism.
  - verify: `PopInteract_Test`: two particles closer than the radius separate symmetrically; a 100k cloud's total momentum is conserved within float tolerance; results identical at 1 and 8 threads.
  - size: L
- [x] M406.P2.T2 — `PopWrangle` (thin `GeoWrangle` variant)
  - files: `Engine/Nodes/Particles/PopWrangle.{h,cpp,reg.inc}`, `Engine/Nodes/Particles/docs/PopWrangle.md`, `Tests/Native/PopWrangle_Test.cpp`
  - approach: A thin `GeoWrangle` subclass or preset in the Particles menu: run-over fixed to points, the Second input available, and the snippet defaulting to a `v@force` line. No edit to `GeoKernelBinding.{h,cpp}`; `@TimeInc`, Time/Frame, `ch()` and Create Parameters are inherited. Docs written fresh. Bundled gtest constraints apply (`INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`).
  - verify: `PopWrangle_Test`: same result as a `GeoWrangle` carrying the same snippet (e.g. `v@force += {0,-9.8,0};` matches `PopForce` gravity); `@TimeInc` equals `loop.dt`/fps.
  - size: M

## Phase 406.3: Proof

- [x] M406.P3.T1 — GUI check and docs
  - files: `Tests/gui/m406_pop_forces.py`, `Engine/Nodes/Particles/docs/*.md`
  - approach: A fountain with gravity, wind, curl noise and interaction; check playback and that toggling each force changes the result. Docs written fresh for every node.
  - verify: the script passes under Xvfb; a frame-48 screenshot sent with SendUserFile for the Feature's UAT.
  - size: M

**Verification gate:** full ctest green including `PopForces_Test`, `PopInteract_Test` and `PopWrangle_Test`; `Tests/gui/m406_pop_forces.py` passes under Xvfb; `PopInteract` at 1M particles timed per substep in `## Decisions` (no threshold).

## Decisions

- 2026-12-05 — **PopInteract at 1M particles: 2655 ms per substep** on a 4-vCPU CI runner (cube side 6, radius 0.1, attraction radius 0.2, ~37 particles per cell; gate run on 4be1d95a2a), down from 21.7 s after the cell-ordered gather rewrite. No threshold.
- 2026-12-05 — **PopSpeedLimit Scale Attribute is a 0–1 blend** toward the clamped velocity, so 0 turns the limit off for that particle (review round 1).
- 2026-12-05 — **PopWrangle stays as a thin variant:** a Particles-menu `GeoWrangle` preset/subclass that runs over points, has the Second input and starts with a `v@force` snippet; no `GeoKernelBinding` changes. (user)
- 2026-11-12 — **Core and field forces plus `PopInteract` (user, /cat-plan grill).**

Shared design: `PLAN/DECISIONS/2026-11-12-geometry-simulation-expansion.md`.
