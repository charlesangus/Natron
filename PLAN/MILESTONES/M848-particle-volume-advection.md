# M848 - Particle Volume Advection

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Let particles follow volumes. A particle-loop node advects particles by a velocity volume (VDB vector grid, e.g. a pyro simulation's `vel`), sampling it at each particle's position per substep, with a blend between setting velocity and adding force; and ParticleEmit can inherit initial velocity from a velocity volume sampled at the birth position. Both work on the CPU and GPU particle paths and in the 2D/3D spaces where it makes sense. User request from F19 - Particles UAT round 3 (2026-12-08): "advect particles by volume; inherit velocity from volume", to land after the pyro work.

Blocked on: F35 - Pyro landing on main (its velocity fields, sampling and sparse-tile layout are what the advection samples) and F19 - Particles landing (the particle nodes, GPU path and pixel/space conventions). Elaborate once both are on main.

Acceptance sketch:
- A particle loop downstream of a pyro solve (or a VDB file with a `vel` grid) carries particles along the smoke, CPU and GPU giving matching results within tolerance.
- ParticleEmit can take initial velocity from a velocity volume at each birth position, combined with its existing velocity controls.
- Sampling outside the volume's active region is defined (zero / nearest / keep) and documented; no caps on grid size.
- Cancels stay prompt; parity and GUI tests cover both features.
