# ParticleAxisForce

Tolerance: exact to float rounding; the test checks one step to 1e-5 and circles to 1% of their radius.

ParticleAxisForce swirls the particles about an axis, like a vortex. Put it in the body of a particle
loop, between a ParticleSolverBegin and a ParticleSolverEnd.

It works like ParticleWind with air that moves differently in each place: around the axis at Orbit
Speed, toward it at Suction Speed and along it at Lift Speed, with a grip on the particles that
fades with distance from the axis. Each selected particle takes

    force += fade * scale * Air Resistance * (air - v)

where scale is the value of Scale Attribute, 1 without one, and fade is 1 within Radius, eases to
0 across Falloff and is 0 beyond it. Particles beyond Radius + Falloff take no force at all: they
are neither swirled nor slowed. With a high Air Resistance the
particles follow the air closely, circling the axis at their own distance from it; with a low one
they lag and fly outward.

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
- **Center** is a point the axis passes through. Center, Axis, Radius, Falloff, Orbit Speed,
  Suction Speed and Lift Speed are used in a loop whose Space is 3D; each has a Pixel twin,
  listed below, for 2D.
- **Axis** is the direction of the axis; only its direction counts. It starts at (0, 1, 0). A zero
  axis is an error.
- **Radius** is the distance from the axis within which the air moves at full speed. It starts
  at 1.
- **Falloff** is the width beyond Radius over which the swirl eases to nothing, with a smooth
  step. 0 gives a hard edge at Radius. It starts at 1.
- **Orbit Speed** is the speed of the air around the axis, in units per second, counterclockwise
  looking down the axis from its tip. It is the same at every distance within Radius, so inner
  particles go around more often. A negative value turns the other way. It starts at 1.
- **Suction Speed** is the speed of the air toward the axis, in units per second. A negative value
  blows the particles away from it. It starts at 0.
- **Lift Speed** is the speed of the air along the axis, toward its tip, in units per second. It
  starts at 0.
- **Air Resistance** is how strongly the particles are pulled to the air's velocity, as in
  ParticleWind. It starts at 1. High values need more substeps on ParticleSolverEnd.

The Pixel twins are used in a loop whose Space is 2D, in pixels and pixels per second:

- **Pixel Center** (`pixelCenter`) starts at (0, 0, 0) and **Pixel Axis** (`pixelAxis`) at (0, 0, 1), the axis across the
  image, so the particles swirl in its plane.
- **Pixel Radius** (`pixelRadius`) and **Pixel Falloff** (`pixelFalloff`) start at 100 pixels.
- **Pixel Orbit Speed** (`pixelOrbitSpeed`) starts at 100, **Pixel Suction Speed** (`pixelSuctionSpeed`) and **Pixel Lift Speed** (`pixelLiftSpeed`) at 0.

## Notes

- On the axis itself there is no direction around or toward it, so only the lift applies there.
- A particle without a `mass` attribute has a mass of 1. A particle whose mass is 0 or less takes
  no force, as in the loop, and the node shows a warning with the number of such particles.
- The node never adds or removes points. It adds `v` and `force` (float vectors) when they are
  absent; a `v`, `force` or `mass` of another type is an error naming it.
