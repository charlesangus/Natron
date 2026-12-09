# ParticleForce

Tolerance: exact to float rounding; the test checks one step to 1e-5.

ParticleForce adds gravity and a constant force to the particles. Put it in the body of a particle
loop, between a ParticleSolverBegin and a ParticleSolverEnd: the body adds forces to each
particle's `force` attribute, and the end node turns them into motion (the velocity changes by
`force / mass` times the substep's length) before it clears `force` for the next substep.

Each selected particle takes

    force += scale * (mass * Gravity + Force)

where scale is the value of Scale Attribute, 1 without one.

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
- **Gravity** is an acceleration, in units per second squared, that starts at (0, -9.8, 0). Each
  particle takes its mass times it, so heavy and light particles fall alike. It is used in a loop
  whose Space is 3D.
- **Pixel Gravity** (`pixelGravity`) is the same acceleration in pixels per second squared, used in a loop whose
  Space is 2D, where 9.8 would move a particle less than a pixel in a second. It starts at
  (0, -200, 0), downwards on the image.
- **Force** is a force added as it is, so a particle of mass 2 moves half as much under it as one
  of mass 1. It starts at 0.

## Notes

- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force, as in the loop, and the node shows a warning with the number of such particles.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
