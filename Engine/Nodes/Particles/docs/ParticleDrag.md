# ParticleDrag

Tolerance: exact to float rounding; the test checks one step to 1e-5.

ParticleDrag slows the particles down. Put it in the body of a particle solver, between a
ParticleSolverBegin and a ParticleSolverEnd. Each selected particle takes a force against its
motion:

    force -= scale * Drag * v

where scale is the value of Scale Attribute, 1 without one. A particle of mass m loses about two
thirds of its speed in m / Drag seconds, so heavy particles keep going longer. To slow particles
toward a moving air rather than to rest, use ParticleWind.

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
- **Drag** is the force per unit of velocity. It starts at 1; 0 leaves the particles alone, and a
  negative value speeds them up. Values large against mass / substep length overshoot: use more
  substeps on ParticleSolverEnd.

## Notes

- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force, as in the loop, and the node shows a warning with the number of such particles.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
