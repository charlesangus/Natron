# ParticleCollide

Tolerance: none recorded.

ParticleCollide collides particles with geometry. Put it in the body of a particle solver, between a
ParticleLoopBegin and a ParticleLoopEnd, after the nodes that set `force`: it reads each
particle's `P`, `v`, `force` and `mass`, predicts where the solver's integrator will take the
particle over the substep, and tests that whole path against the collider. A particle that would
cross the surface is stopped where it crosses, responds there, and completes the substep from the
hit. A fast particle cannot pass through a thin wall between two substeps, because the path is
tested in steps of at most half a voxel.

ParticleCollide writes `P` and `v` so that the solver's step lands the particle where the collision
put it; `force` is left alone. Dead particles are skipped.

ParticleCollide must be the last node in the body that changes `P`, `v` or `force`. Several ParticleCollides
may follow one another, one per collider: each adds its hits to those of the ones before it in the
substep, and starts from where the substep really starts. Nodes after them may change other
attributes, for example clear `stuck`.

Outside a solver a step is one frame, ending at the frame shown, and the output `P` is where the
integrator would start that frame, not where the collision put the particle: only a solver's step
moves it there.

A thin collider moving fast is followed by blending its distance field between frames. When it
moves more than its own thickness in one substep, particles can miss it; raise the solver's
Substeps.

## Collision Geometry

- **Polygons** become a signed distance field at Voxel Size, a band reaching three voxels to either
  side of the surface. A closed mesh (every edge shared by two polygons) has an inside and an
  outside, and a particle that starts inside is pushed out along the field's gradient, or, deeper
  than the band, back the way it came until it reaches the band.
- **Open meshes** (a plane, a single-sided wall) have no inside. They become an unsigned narrow
  band: a shell one voxel thick on each side of the surface, which particles collide with from
  either side, coming to rest about a voxel from the surface. One open part makes the whole
  collider open: a closed mesh merged with an open one is a shell too, and particles inside it
  stay inside.
- **A distance VDB** on the input is used as it is, at its own voxel size: the one named `surface`,
  otherwise the first float or double VDB. A level set is signed; any other distance grid is read
  as unsigned. A fog volume is an error.
- **Nothing to collide with.** Geometry with no polygons and no distance VDB is a no-op, and the
  node says so in its info.

The field is built once per collider frame and kept while the collider does not change, so the
substeps of a frame share it. While a field is built from polygons, the node's info shows how many
voxels it takes.

### Moving and deforming colliders

The collider is read at the whole frames on either side of each substep, and the distance is
blended between the two over the substep, so a moving or deforming collider is followed between
frames. Its surface velocity comes from a vector attribute `v` on its points, or else from the
change of its points' positions between the two frames when they have the same points; a vector
VDB named `v` on the input is used as it is. A hit responds to the velocity relative to that
surface velocity, so a moving collider carries the particles it touches.

## Controls

**Response** is what a particle does when it hits.

- **Bounce** reflects the velocity relative to the surface: the part into the surface comes back
  out scaled by Restitution, and the part along it slows by Friction (below).
- **Slide** is Bounce with no rebound: the particle stays on the surface and moves along it.
- **Stick** sets the point attribute `stuck` (int) to 1 and `stuckid` (int) to a number naming
  this ParticleCollide. A stuck particle moves with the surface under it on every later substep,
  without a hit, until something sets `stuck` back to 0. Other ParticleCollides leave it alone; one
  stuck with `stuckid` 0 is taken over by the first ParticleCollide it meets. A particle stuck to the
  ground plane keeps to it only while it is within 0.001 of it.
- **Kill** sets `dead`, and the solver removes the particle at the end of the substep.

**Restitution** (Bounce) is the share of the speed into the surface a bouncing particle keeps: 1
bounces back as high as it fell from, 0.5 a quarter as high, 0 not at all.

**Friction** (Bounce and Slide) slows a particle along the surface, relative to the surface: a hit
takes away Friction times the speed it takes away into the surface, and never reverses the
particle. A particle resting on a surface under gravity `g` slides `v²/(2·Friction·g)` from speed
`v`, however many substeps the solver takes. Values above 1 are allowed.

**Voxel Size** is the size of the voxels of the distance field built from polygons. Smaller follows
the surface more closely and costs more memory and time. When it is much larger than the spacing
of the particles (read at the first substep of each frame), the node's info suggests a size near
that spacing; for a distance VDB on the input it suggests a finer VDB.

**Ground Plane** adds an infinite, still plane, with or without Collision Geometry.

- **Ground Position** is a point on the plane.
- **Ground Normal** is the direction the plane faces; particles stay on that side.

## Hit attributes

On the substep a particle hits, ParticleCollide sets these point attributes; on every other substep they
are 0. With several ParticleCollides in a body, the first in each substep clears them and the others add
their hits.

- `hitnum` (int): 1.
- `hittime` (float): the frame of the hit, a fraction of the way through the substep.
- `hitpos` (vector): where the particle met the surface.
- `hitN` (normal): the surface normal there.
- `hitv` (vector): the collider's surface velocity there, in units per second.

## Notes

- The integrator is read from the enclosing ParticleLoopEnd; changing it there re-cooks this node.
- A particle has no size: it collides as a point.
