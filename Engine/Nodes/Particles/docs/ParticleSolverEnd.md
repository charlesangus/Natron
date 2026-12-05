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

## Particle attributes

All are point attributes.

- `P`: the position.
- `v` (vector): the velocity, in units per second. Added at zero when absent.
- `force` (vector): the force the body adds up, cleared after each substep. Added at zero when
  absent. A body adds to it, for example a GeoWrangle over Points with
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

## Controls

- **Start Frame**, **Substeps**, **Reset Simulation**, **Cache Simulation**, **Cache Memory**,
  **Spill To Disk** and **Loop Name** work as on GeoSolverEnd. The substep's time in seconds is
  `loop.dt` divided by the project frame rate, which a GeoWrangle reads as `@TimeInc`.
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

The result does not depend on the number of threads.

## Example

To drop the points of a grid under gravity:

1. A GeoPrimitive makes a grid.
2. A ParticleSolverBegin set to Prev Frame takes it.
3. A GeoWrangle over Points adds gravity: `v@force += {0, -9.8, 0};`
4. A ParticleSolverEnd closes the solver.

At frame 25 at 24 frames per second, the points have fallen about 5 units: 4.9 exactly with Constant
Acceleration.
