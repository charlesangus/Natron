# ParticleAttract

Tolerance: exact to float rounding; the tests check one step to 1e-5 and convergence onto the targets to 1e-3.

ParticleAttract pulls the particles to targets with damped springs. Put it in the body of a particle
loop, between a ParticleSolverBegin and a ParticleSolverEnd. Each selected particle takes

    force += scale * (Strength * (target - P) - Damping * v)

where scale is the value of Scale Attribute, 1 without one. Strength pulls the particle in and
Damping brakes it, so it settles on its target rather than swinging about it.

The node has two inputs: **Particles**, the stream from the loop, and **Targets**, the points
to pull to in Targets mode. Targets is read at the frames either side of each substep, with its
positions interpolated between them when the two frames have the same points, so particles
follow animated targets smoothly.

## Controls

- **Enable** turns the node on and off. It can be animated, to apply the node over some frames only.
- **Group** is a pattern over the points that picks the particles it acts on: point numbers and
  ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute` comparisons
  (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^` (remove the
  term's points). Blank is every particle.
- **Scale Attribute** names a point attribute with one component, such as a float, that multiplies
  the node's effect particle by particle: 0 turns it off for that particle, 2 doubles it. Blank
  applies it in full everywhere. An attribute that does not exist, or one with more than one
  component, is an error naming it.
- **Mode** chooses the targets.
  - **Goal** pulls every particle to the **Goal** position, which can be animated.
  - **Targets** pulls each particle to a point of the Targets input, chosen by **Match**:
    - **Id** picks the target whose `id` attribute equals the particle's `id`. Points without an
      `id` attribute use their point number. When two targets share an id, the first wins. A
      particle with no target of its id takes no force.
    - **Nearest** picks the target point nearest the particle, again at each substep.
- **Strength** is the force per unit of distance to the target. It starts at 4. Values large
  against mass / substep length overshoot: use more substeps on ParticleSolverEnd.
- **Damping** is the force per unit of velocity against the motion. 2 * sqrt(Strength * mass)
  settles fastest without overshooting; less swings about the target, more creeps toward it. It
  starts at 4, which settles a mass of 1 at the default Strength. Damping brakes the particle's
  own velocity, so particles trail a moving target a little.

## Notes

- With Targets mode and nothing connected to Targets, or no points on it, the node leaves the
  particles alone and shows a message saying so.
- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force, and the node shows a warning with the number of such particles.
- An `id` that is not a number is an error naming it.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
