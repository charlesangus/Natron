# ParticleEmit

Tolerance: none recorded.

ParticleEmit gives birth to particles from the geometry on its Source input and adds them to the
particles on its Particles input. It belongs in the body of a particle solver, between
ParticleLoopBegin and ParticleLoopEnd, where it cooks once per substep. Outside a solver a
step is one frame.

Each new particle gets:

- `P`: a place on the source, from its points, its polygons or its polylines.
- `id`: a number no particle of the simulation had before. The next free id is kept in the
  internal detail attribute `__nextid`, so ids are never reused, even after particles die, and a
  re-run of the simulation numbers its particles the same way.
- `age` at 0, and `life` from Life and Life Variance.
- `v`: Initial Velocity, varied by Velocity Variance, plus the source's `v` where the particle
  is born times Inherit Velocity.
- `pscale` from Pscale, the width the viewer draws the particle's point at, or from Pixel
  Pscale in a solver whose Space is 2D.
- every source attribute Inherit Attributes lists, interpolated where it is born. An inherited
  `pscale` replaces Pscale and Pixel Pscale.

In a solver whose Space is 2D, the z of `P` and `v` is 0 at birth, and `pscale` is a radius in
pixels, as Particle Render draws it.

`force` and `dead` start at 0, and `mass` at 1 when the stream has a mass attribute. An
inherited `mass` or `pscale` is stored as a float whatever its type on the source.

Particles already in the stream keep living and moving as before. When ParticleEmit adds an
attribute they lack, they get a value that changes nothing: `life` +infinity, so they never die
of age, `mass` 1, `pscale` 1, which is what a missing `pscale` means everywhere, and 0 for `v`, `force`, `age` and every other
attribute.

The count is exact: a substep gives birth to the whole part of Birth Rate times its length in
seconds, plus what earlier substeps left over, and keeps the fraction left over for the next in
an internal detail attribute named `__birthcarry_` followed by the node's full name, groups
included. 100 per second over one second gives 100 particles whatever the substeps. Renaming the
node, or a group around it, starts its fraction afresh. Detail attributes starting with `__` are
internal and are not exported to USD.

A deforming source is followed between frames: at a substep between two frames, when the two
have the same points, its positions and its other float point attributes are interpolated
between the two, and everything else comes from the nearer frame. When they do not have the
same points, all of the nearer frame is used.

The random choices depend on the seed, the frame, the substep and the node, never on the
number of threads, so a simulation gives the same particles every time it runs.

## Controls

- **Emission Type**: where particles are born.
  - **Points**: at the source's points.
  - **Surface**, the default: anywhere on its polygons, as many per unit of area everywhere.
    A source with no polygons gives no particles, with a message saying so.
  - **Curves**: anywhere along its polylines, as many per unit of length everywhere.
- **Group**: the part of the source used, as a group pattern over its points with Points and
  over its primitives otherwise. Empty uses all of it.
- **Birth Rate** (5000): particles born per second.
- **Impulse Count** (0): particles born at once on the first substep of every frame, besides
  Birth Rate.
- **Density Attribute** (empty): a numeric source attribute whose first component weights
  where particles are born. Values below zero count as zero. With Points it is read from the
  points; otherwise from the vertices, points or primitives, the first that has it, and
  interpolated across each polygon or segment. Naming an attribute the source lacks is an error.
- **Seed** (0): changes the random choices.
- **Life** (100) and **Life Variance** (0): seconds a particle lives, plus or minus up to the
  variance, never below zero.
- **Initial Velocity** (0, 2, 0) and **Velocity Variance** (0, 0, 0): the velocity a particle is
  born with, each component varied by up to the variance either way.
- **Inherit Velocity** (1): how much of the source's `v` is added to the initial velocity.
- **Inherit Attributes** (`Cd`): source attributes the particles take, as names or globs
  separated by spaces, `^` before one to leave it out. `P`, `v`, `id`, `age`, `life`, `dead`
  and `force` belong to the particles and are never taken.
- **Pscale** (0.05): the size each particle is born with, in scene units, written to its
  `pscale`, in a solver whose Space is 3D. USD exports and the viewer draw the point this wide.
- **Pixel Pscale** (2): the size each particle is born with in a solver whose Space is 2D, in
  pixels, written to its `pscale`. Particle Render draws each particle as a disc of this radius.

## Example

A grid as Source, a ParticleLoopBegin into ParticleEmit's Particles input, then a ParticleForce with its
default gravity into ParticleLoopEnd: on the defaults, particles leave the grid upwards at 5000
per second and fall back, a fountain the viewer shows when it is connected to ParticleLoopEnd.
