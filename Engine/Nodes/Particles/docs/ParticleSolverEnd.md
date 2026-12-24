# ParticleSolverEnd

Tolerance: none recorded.

ParticleSolverEnd closes a particle solver opened by the ParticleSolverBegin nodes above it.
Particles are the points of the geometry. At each substep the body cooks on the particles of
the substep before, then this node:

1. moves every particle from its velocity `v` and its `force`, as Integrator says;
2. adds the substep's time in seconds to `age`;
3. sets `dead` on every particle whose `age` is past its `life`;
4. removes the particles whose `dead` is set;
5. sets `force` back to zero, so the body of the next substep starts from no force.

## Building the loop

Choosing **ParticleSolver** from the Nodes menu builds the loop around the selection: a
ParticleSolverBegin, a ParticleEmit, and this node, named `ParticleSolver<N>Begin` and
`ParticleSolver<N>End`, with `ParticleSolver<N>` as this node's Loop Name. ParticleSolverBegin
describes what is built, from a selected image included, which gives a ParticleEmitImage and
sets Space to 2D. View this node to play the simulation.

## Particle attributes

All are point attributes.

- `P`: the position.
- `v` (vector): the velocity, in units per second. Added at zero when absent.
- `force` (vector): the force the body adds up, cleared after each substep. Added at zero when
  absent. A body adds to it, for example a ParticleWrangle with
  `v@force += {0, -9.8, 0};`, which is gravity for particles of mass 1.
- `mass` (float): divides force. A particle without it has a mass of 1, and one with a mass of
  0 or less is not moved by force.
- `age` (float): seconds since birth. Added at zero when absent.
- `life` (float): seconds the particle lives. Without it, or at +infinity, a particle never dies
  of age.
- `dead` (int): set to 1 to remove the particle at the end of the substep.
- `id` (int): numbers the particles. When absent it is added, numbering them in point order.
  Removing a particle never gives its id to another.
- `pscale`: the particle's size, carried along.

A ParticleCollide in the body adds its own: `stuck` and `stuckid` (int) for particles stuck to a
collider, and on every hit `hitnum` (int), `hittime` (float), `hitpos` (vector), `hitN` (normal)
and `hitv` (vector). ParticleCollide describes them.

## Controls

- **Start Frame**, **Substeps**, **Reset Simulation**, **Cache Simulation**, **Cache Memory**,
  **Spill To Disk** and **Loop Name** work as on GeoSolverEnd. The substep's time in seconds is
  `loop.dt` divided by the project frame rate, which a ParticleWrangle reads as `@TimeInc`.
- **Integrator** chooses how a substep of dt seconds moves a particle, with a = force / mass:
  - **Euler**: `P += v * dt`, then `v += a * dt`.
  - **Symplectic Euler**, the default: `v += a * dt`, then `P += v * dt`. As cheap as Euler,
    and orbits and springs stay stable.
  - **Constant Acceleration**: `P += v * dt + a * dt * dt / 2`, then `v += a * dt`. Exact under a constant
    force.
- **Space** chooses where the particles move:
  - **3D**, the default: anywhere in space.
  - **2D**: in the z = 0 plane, for particles on an image, whose x and y are then the image's
    canonical coordinates (pixels, x scaled by the pixel aspect ratio). The z of `force` is
    ignored, and every substep sets the z of `P` and `v` to 0 after moving the particles.
    ParticleEmit and ParticleEmitImage give birth with the z of `P` and `v` at 0. The nodes of
    the body that have scene-length knobs read their Pixel twins in 2D instead (Pixel Gravity,
    Pixel Pscale and so on), whose defaults are sized for an image, so the particles move
    visibly on the defaults. Changing Space recooks them.

The result does not depend on the number of threads.

## GPU

With a GPU available, a frame is solved with the particles kept on the GPU when every node of the
body has a GPU form and there are enough particles for the GPU to be faster; a small simulation
solves on the CPU. The substeps of a frame, including the movement, ageing, removal of dead
particles and the nodes of the body, run on the GPU. ParticleEmit gives birth on the GPU where it
can, and on the CPU otherwise; ParticleEmit describes when.

The particles stay on the GPU from frame to frame of a forward solve: they are uploaded once, and
each following frame continues from them, so only the frame asked for is read back. They are
uploaded again when the solve cannot continue from them: scrubbing back to an earlier frame,
**Reset Simulation**, an edit upstream of the loop, an aborted solve, or the GPU needing the memory
for something else. Substeps are queued one after the other without waiting for the CPU, except
before a ParticleCollide, ParticleAttract or ParticleWrangle that reads a side input, which needs that
input ready on the GPU first.

**Reset Simulation** releases the GPU memory the particles held at once. After an edit upstream of
the loop, the memory is released at the next solve, or sooner when the GPU needs it.

Otherwise the frame solves on the CPU, with the same result. When a node of the body is the
reason, the node shows a message naming it, starting with "Ran on the CPU: ", for example a node
with no GPU form, a ParticleWrangle with a loop, or a body that branches or merges the particles.
A GeoWrangle has no GPU form, so a GeoWrangle in the body keeps the simulation on the CPU; use a
ParticleWrangle instead.

When the GPU runs out of memory or fails during a frame, that frame solves again on the CPU, the
node shows the reason as a warning starting with "Ran on the CPU: ", and the simulation stays on
the CPU until a control or an input changes. An emitter that fails also keeps the simulation on the
CPU until then, and the CPU solve shows its error. A ParticleEmit with nothing on its Source input
does not fail: it gives birth to nothing and shows a message saying so, and the loop runs with the
particles it already has.

The GPU computes in single precision, the CPU in double, so the particles differ by float
rounding. Near a ParticleCollide's surface a few particles, about one in a thousand, can take a
slightly different path, since the two find the hit point at slightly different places.

## Example

To drop the points of a grid under gravity:

1. A GeoPrimitive makes a grid.
2. A ParticleSolverBegin takes it on Initial Particles.
3. A ParticleWrangle adds gravity: `v@force += {0, -9.8, 0};`
4. A ParticleSolverEnd closes the loop.

At frame 25 at 24 frames per second, the points have fallen about 5 units: 4.9 exactly with Constant
Acceleration.
