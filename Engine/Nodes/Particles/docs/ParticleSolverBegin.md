# ParticleSolverBegin

Tolerance: none recorded.

ParticleSolverBegin opens a particle solver, which the ParticleSolverEnd below it closes. The
nodes between them are the solver's body: they cook once per substep and act on the particles,
which are the points of the geometry.

- **Source** is the geometry this node works on.
- **Method** chooses what it outputs to the body:
  - **Prev Frame**: the particles of the substep before. Its Source is what the simulation
    starts from: the first solved frame starts from Source at Start Frame.
  - **Input**: Source at the time being solved, to bring live geometry into the solver, such as
    an emitter whose shape is animated or an object that moves.

A solver needs one ParticleSolverBegin set to Prev Frame, and may have more set to Input. A
ParticleSolverBegin and a GeoSolverBegin open the same kind of solver: either can be used inside
a ParticleSolverEnd's body, and a ParticleSolverBegin under a GeoSolverEnd opens a geometry
solver that does not move its points.

Outside a cook of the solver, for example when it is viewed on its own, it shows its Source.

See ParticleSolverEnd for what happens to the particles at each substep.
