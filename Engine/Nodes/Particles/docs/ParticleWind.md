# ParticleWind

Tolerance: exact to float rounding; the test checks one step to 1e-5 and the converged velocity to 1e-3.

ParticleWind blows the particles along with a moving air. Put it in the body of a particle solver,
between a ParticleSolverBegin and a ParticleSolverEnd. Each selected particle takes

    force += scale * Air Resistance * (Wind - v)

where scale is the value of Scale Attribute, 1 without one. A particle slower than the wind is
pushed along, one faster is held back, and one moving with the wind takes no force: left in the
wind, every particle ends up moving at the wind's velocity. A particle of mass m closes about two
thirds of the difference in m / Air Resistance seconds.

With Wind at 0, ParticleWind is the same as ParticleDrag.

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
- **Wind** is the velocity of the air, in units per second. It starts at (1, 0, 0). It is used in
  a loop whose Space is 3D.
- **Pixel Wind** (`pixelWind`) is the velocity of the air in pixels per second, used in a loop whose Space is
  2D. It starts at (100, 0, 0).
- **Air Resistance** is how strongly the particles are pulled to the wind's velocity, as a force
  per unit of velocity difference. It starts at 1; 0 leaves the particles alone. Values large
  against mass / substep length overshoot: use more substeps on ParticleSolverEnd.

## Notes

- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force, as in the loop, and the node shows a warning with the number of such particles.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
