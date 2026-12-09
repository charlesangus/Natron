# ParticleWrangle

Tolerance: exact to float rounding; the tests check that it matches a GeoWrangle with the same snippet bit for bit, ParticleForce's gravity to 1e-6, and `@TimeInc` to 1e-8.

ParticleWrangle runs a snippet of the geometry kernel language over every particle. Put it in the body
of a particle solver, between a ParticleSolverBegin and a ParticleSolverEnd, for the forces and
effects no other node gives. It is a GeoWrangle that always runs over points and lives in the
Particles menu; the language, the functions and the controls are GeoWrangle's, documented there.

A new ParticleWrangle starts with

    v@force += {0, -9.8, 0};

which adds a gravity of 9.8 downward to every particle's force, the same as a ParticleForce with its
default gravity on particles of mass 1. Edit or replace it.

## Inputs

- **Particles** are the particles the snippet reads and changes, usually the output of the
  ParticleSolverBegin above or of the force nodes before it.
- **Second** is optional geometry the snippet can read but not change, through `@opinput1_name`
  and the functions that take an input number of 1: targets to steer to, a surface to sample, or
  a second ParticleSolverBegin reading the incoming particles.

## Controls

- **Group** limits the run to a group of points. Particles outside it keep their values.
- **Snippet** holds the program. An empty snippet passes the particles through unchanged.
- **Create Parameters** adds a user parameter for every name the snippet reads with a `ch`
  function that the node lacks, so the snippet's constants can be animated.

## In a particle solver

The loop runs the body once per substep. Each substep starts with every particle's `force` at
zero; the nodes in the body add to it, and ParticleSolverEnd then moves the particles by their
`v`, changes `v` by `force / mass`, and ages them.

- `v@force` is the force on the particle. Add to it (`+=`) rather than setting it, so the forces
  of the nodes before this one are kept. A particle without `mass` has a mass of 1, so a force
  of 9.8 is an acceleration of 9.8; for an acceleration whatever the mass, multiply by `f@mass`
  when the particles have one.
- `v@v` is the velocity, in units per second. Setting it changes the particle's speed at once,
  before this substep moves it.
- `@P` can be set directly; ParticleSolverEnd still adds `v` times the substep's length to it
  afterwards.
- `@TimeInc` is the length of one substep in seconds: the substep's frames divided by the
  project frame rate. `v@v *= 1 - 0.5 * @TimeInc;` slows the particles by the same amount per
  second whatever the number of substeps.
- `@Frame` and `@Time` are the substep's frame and time, between whole frames when there are
  several substeps.
- `i@dead = 1;` removes the particle at the end of the substep. Prefer it to removing points in
  the snippet.
- `f@age` is the particle's age in seconds and `f@life` its lifespan; `i@id` numbers it for its
  whole life.

## Example

Swirl the particles about the vertical axis, more strongly near it, with a strength that can be
animated after pressing Create Parameters:

    vector away = set(@P.x, 0, @P.z);
    float r = max(length(away), 0.1);
    v@force += chf("swirl") * cross({0, 1, 0}, away) / (r * r);
