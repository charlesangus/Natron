# ParticleSpeedLimit

Tolerance: exact to float rounding; the test checks the clamped speed to 1e-5.

ParticleSpeedLimit keeps the particles' speed between a minimum and a maximum. Put it in the body of a
particle solver, between a ParticleSolverBegin and a ParticleSolverEnd. It changes the length of
each selected particle's `v` and keeps its direction.

The body runs before the end node integrates the substep, so ParticleSpeedLimit clamps `v` before the
substep's forces change it: a particle can leave a substep a little faster than the maximum when
a strong force acts on it. Put ParticleSpeedLimit after the force nodes in the body; the limit holds
from one substep to the next.

## Controls

- **Enable** turns the node on and off. It can be animated, to apply the node over some frames only.
- **Group** is a pattern over the points that picks the particles it acts on: point numbers and
  ranges (`0-10`, `0-20:2`), group names or globs, `*` for everything, `@attribute` comparisons
  (`@P.x<0`), and the prefixes `!` (everything the term does not select) and `^` (remove the
  term's points). Blank is every particle.
- **Scale Attribute** names a point attribute with one component, such as a float, that blends
  each particle between its own `v` and its limited `v`: 0 turns the limits off for that particle,
  1 applies them in full, and 0.5 moves the speed halfway to the limit. Values are clamped to 0 to
  1, so 2 is the same as 1. Blank applies the limits in full everywhere. An attribute that does
  not exist, or one with more than one component, is an error naming it.
- **Minimum Speed** is the slowest a moving particle may go, in units per second. Slower particles
  are sped up along their direction. A particle at rest has no direction and stays at rest. It
  starts at 0, no minimum.
- **Maximum Speed** is the fastest a particle may go, in units per second. Faster particles are
  slowed along their direction. It starts at 10. When it is below Minimum Speed, it wins. Minimum
  Speed and Maximum Speed are used in a loop whose Space is 3D.
- **Pixel Minimum Speed** (`pixelMinimumSpeed`) and **Pixel Maximum Speed** (`pixelMaximumSpeed`) are the same limits in pixels per second,
  used in a loop whose Space is 2D. They start at 0 and 1000: the 3D maximum of 10 would stop
  2D particles within a few pixels.

## Notes

- ParticleSpeedLimit changes `v` only; it does not read `mass`, so massless particles are clamped too.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
