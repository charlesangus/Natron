# ParticleEmit

Tolerance: none recorded.

ParticleEmit gives birth to particles from the geometry on its Source input and adds them to the
particles on its Particles input. It belongs in the body of a particle solver, between
ParticleSolverBegin and ParticleSolverEnd, where it cooks once per substep. Outside a loop a
step is one frame. Choosing **ParticleSolver** from the Nodes menu builds it there with the
selection on Source, and a ParticleSolverBegin and ParticleSolverEnd around it; ParticleSolverBegin
describes that. With an image selected it builds a ParticleEmitImage instead.

Each new particle gets:

- `P`: a place on the source, from its points, its polygons or its polylines.
- `id`: a number no particle of the simulation had before. The next free id is kept in the
  internal detail attribute `__nextid`, so ids are never reused, even after particles die, and a
  re-run of the simulation numbers its particles the same way.
- `age` at 0, and `life` from Life and Life Variance.
- `v`: Initial Velocity, varied by Velocity Variance, plus the source's `v` where the particle
  is born times Inherit Velocity.
- `pscale` from Pscale, the width the viewer draws the particle's point at, or from Pixel
  Pscale in a loop whose Space is 2D.
- every source attribute Inherit Attributes lists, interpolated where it is born. An inherited
  `pscale` replaces Pscale and Pixel Pscale.

In a loop whose Space is 2D, the z of `P` and `v` is 0 at birth, and `pscale` is a radius in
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
  - **Volume**: anywhere inside its float VDB grids; see Volume emission below.
- **Group**: the part of the source used, as a group pattern over its points with Points and
  over its primitives otherwise. Empty uses all of it.
- **Birth Rate** (5000): particles born per second. With Emission Type Volume, Rate Mode says
  what it counts.
- **Rate Mode** (`rateMode`, Total), with Emission Type Volume only:
  - **Total**: Birth Rate particles per second in all the grids together.
  - **Per Unit Volume**: Birth Rate particles per second for each scene unit cubed of the
    grids, the volume of a fog weighted by its density times Density Scale. A source with no
    volume gives no particles and no error.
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
  born with, in scene units per second, each component varied by up to the variance either way.
  Used in a loop whose Space is 3D.
- **Pixel Initial Velocity** (`pixelInitialVelocity`, 0, 300, 0) and **Pixel Velocity Variance** (`pixelVelocityVariance`, 0, 0, 0): the same
  in pixels per second, used in a loop whose Space is 2D. The defaults send particles up the
  image, so a 2D loop moves visibly on its defaults; with gravity at its 2D default they rise
  about 225 pixels and fall back.
- **Inherit Velocity** (1): how much of the source's `v` is added to the initial velocity.
- **Inherit Attributes** (`Cd`): source attributes the particles take, as names or globs
  separated by spaces, `^` before one to leave it out. `P`, `v`, `id`, `age`, `life`, `dead`
  and `force` belong to the particles and are never taken.
- **Pscale** (0.05): the size each particle is born with, in scene units, written to its
  `pscale`, in a loop whose Space is 3D. USD exports and the viewer draw the point this wide.
- **Pixel Pscale** (`pixelPscale`, 2): the size each particle is born with in a loop whose Space is 2D, in
  pixels, written to its `pscale`. ParticleRender draws each particle with this radius when its
  Size Mode is Pscale, or Auto with a Sprite connected; by default it draws every particle as
  a point of Point Size pixels.
- **Volume Mode** (`volumeMode`, Auto), with Emission Type Volume only: how a grid is read.
  - **Auto**: Inside SDF for a grid whose class is level set, Fog Density for any other.
  - **Inside SDF**: uniformly wherever the signed distance is below zero, the deep interior
    included.
  - **Fog Density**: in the active voxels, twice as many where the density is twice as high.
    Zero and negative densities give no particle.
- **Volume Grid** (`volumeGrid`, empty): the VDB grids of the source particles are born in, as names or globs
  separated by spaces, `^` before one to leave it out. Empty uses every float grid of the kind
  Volume Mode reads: level sets for Inside SDF, the other grids for Fog Density. Births are
  split between grids by their volume. Grids that are not float are passed over, with a warning
  naming them.
- **Density Scale** (`densityScale`, 1), with Emission Type Volume only: multiplies a fog's density. Where
  particles are born does not change, but with Rate Mode Per Unit Volume it scales how many
  there are, and it weights a fog against the other grids.

## Volume emission

With Emission Type Volume the particles are born inside the float VDB grids of the Source. A level set is filled uniformly with Inside
SDF, with the deep interior included even where the grid stores only its band. A fog is
filled in proportion to its density with Fog Density. Positions are jittered inside the voxels
and placed through the grid's transform, so grids that are scaled, rotated or sheared fill their
world-space volume evenly.

The volume of each grid is worked out once for its content, Volume Mode and Density Scale and
reused while they do not change, so a moving emitter or a changing Birth Rate does not rebuild
it. A grid of any size is used, and the memory held grows with the number of its active voxels and
tiles. Births from a volume are sampled on the GPU when they can be; see Births on the GPU.

A source with no float grid of the kind, a level set with no interior, and a fog with no density
all give no particles and a message saying why. In a loop whose Space is 2D the particles are
flattened to z 0, as with the other emission types.

## Births on the GPU

When the loop solves on the GPU, ParticleEmit samples its births there too. The source's points,
polygons, polylines or grids are uploaded once and kept while the source does not change, so a frame
uploads no births from the CPU.
The positions, velocities, lifetimes and inherited attributes of the particles then match the CPU's
to within float precision.

The births are sampled on the CPU instead, with the same result, when:

- the emitter is a ParticleEmitImage, always;
- Density Attribute weights Surface or Curves emission (Points emission is weighted on the GPU);
- the births would add an attribute the particles do not have yet, since the GPU adds no columns
  to particles already there;
- Inherit Attributes takes an attribute that is not a float scalar or vector, or that the GPU
  cannot read;
- an emission from Volume has a grid whose transform is not linear;
- the device has no 64-bit integer support;
- the GPU refuses the memory for the source's tables.

A frame whose emitters partly fall back still solves on the GPU, with the births of those emitters
sampled on the CPU and added to the particles there.

## Source and the loop

Connect the emitter geometry directly to Source. A Source that reaches a ParticleSolverBegin,
whether its own or an enclosing loop's, carries the previous frame's particles, which then become the
geometry new particles are born from: the node shows a warning saying so and keeps cooking.

A ParticleEmit created on its own from the menu with a node selected takes that node on
Particles, its main input, as it would follow a ParticleSolverBegin or another node of the loop
body; connect the emitter geometry to Source by hand. Choosing **ParticleSolver** instead puts the
selected geometry on Source.

With nothing on Source, no particle is born: the particles on Particles pass through, and the node
shows a message saying Source is empty. ParticleSolver with nothing selected builds the emitter
that way, so the loop runs until Source is connected.

## Example

Select a grid and choose ParticleSolver from the Nodes menu: ParticleEmit takes the grid on Source.
Add a ParticleForce with its default gravity before ParticleSolverEnd and view ParticleSolverEnd:
on the defaults, particles leave the grid upwards at 5000 per second and fall back, a fountain.
