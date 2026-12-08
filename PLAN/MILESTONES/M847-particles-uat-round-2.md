# M847 - Particles UAT Round 2

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Fixes from F19 - Particles UAT round 3 (user, 2026-12-08):
- A **ParticleNoise** node giving easy access to all of the project's noise functionality as a particle force/velocity field, replacing ParticleCurlNoise while keeping its curl-noise mode (divergence-free) as one option. CPU and GPU paths, 2D pixel-scale defaults like the other forces.
- **Particles as a top-level menu:** the particle nodes' menu moves out of 3D to its own top-level group in the Nodes menu and toolbox (with its icon), keeping the Particle Loop entry first and the Forces submenu.

Member of F19 - Particles: branches off and merges into `feature/f19-particles` (PLAN-FORMAT §9b). Epic: E22 - Simulation And Solvers.

Blocked on: elaboration only (claimed by natron-executor-2; elaborated at claim) — needs a survey of the noise functions available in the codebase (native noise nodes, kernel/shader noise libraries) to define ParticleNoise's modes and knobs.

Acceptance sketch:
- ParticleNoise exposes every noise type the project's noise library offers (incl. curl), with frequency/amplitude/octaves-style controls matching the existing noise nodes, on CPU and GPU with parity; ParticleCurlNoise is gone (no backward compatibility).
- The Particles menu is a top-level Nodes-menu group and toolbox button with an icon; the menu and toolbox GUI checks cover it.
