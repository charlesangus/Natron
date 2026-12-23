# ParticleSolverBegin

Tolerance: none recorded.

ParticleSolverBegin opens a particle solver, which the ParticleSolverEnd below it closes. The nodes
between them are the loop's body: they cook once per substep and act on the particles, which are
the points of the geometry.

The ParticleSolverBegin and ParticleSolverEnd nodes are listed on their own in the Nodes menu's Loop
submenu, beside the other loop nodes.

## Building a particle solver

Select the geometry the particles should come from, or an image, and choose **ParticleSolver**
from the Nodes menu, first in Particles. One undo step builds:

- a ParticleSolverBegin named `ParticleSolver<N>Begin`;
- a ParticleEmit between the two, with the selected node connected to its Source when exactly
  one node is selected, as when any node is created from the menu. A selected image builds a
  ParticleEmitImage instead, with the image on its Image input, and sets the ParticleSolverEnd's
  Space to 2D. With nothing or several nodes selected the ParticleEmit is built with its Source
  empty, and reports it;
- a ParticleSolverEnd named `ParticleSolver<N>End`, whose Loop Name is `ParticleSolver<N>`.

N is the first number from 1 that no ParticleSolverEnd uses as its Loop Name and no node named
`ParticleSolver<N>Begin` or `ParticleSolver<N>End` already takes in the same group. The nodes are
built in the group of the selection. Renaming a ParticleSolverEnd leaves its Loop Name as it was.
Add forces and the other body nodes between the emitter and the ParticleSolverEnd, and view
ParticleSolver<N>End to play the simulation.

The same loop is built by `app.createLoopPair("ParticleSolver", group, source)` in a script, which
returns the Begin, the End and then the emitter.

## Controls

- **Initial Particles** (optional input) is the geometry the simulation starts from: the first
  solved frame, at Start Frame, takes it as its particles, and the emitters of the body add to
  them. Leave it empty to start from no particles, as the loop builds it. Emitter geometry does
  not go here but into the ParticleEmit's Source.

The node has one mode, with no Method choice: it outputs the particles of the substep before.
A loop needs one ParticleSolverBegin. A GeoSolverBegin set to Input can bring live geometry, such as
an object that moves, into the body of a ParticleSolverEnd, and a ParticleSolverBegin under a
GeoSolverEnd opens a geometry loop that does not move its points.

Outside a cook of the loop, for example in a script or a render of it on its own, it shows its
Initial Particles.

## Viewing the body

A viewer connected to this node or to another node of the body shows the particles there from
the loop's kept frame before, as GeoSolver's Viewing the body describes, and never solves. Play
or show the ParticleSolverEnd to solve the frames first: until frame f - 1 is solved, the node
shows its Initial Particles, as at Start Frame, and an edit anywhere in the body does the same
until the loop is solved again.

## Wrong wiring

A ParticleEmit whose Source reaches a ParticleSolverBegin, directly or through other nodes, shows
a warning: the node outputs the particles of the frame before, so they become the geometry new
particles are born from. Connect the emitter geometry to the ParticleEmit's Source, not through
the loop.

See ParticleSolverEnd for what happens to the particles at each substep.
