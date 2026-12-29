# PyroVortexConfine

PyroVortexConfine is a pyro microsolver that strengthens the swirls already in the smoke. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Advection and the pressure solve smooth small swirls away a little at every substep. Each substep, this node measures the vorticity, how fast the smoke spins, at every velocity voxel. It then pushes around each vortex core, towards the side the spin already carries the smoke. The push is Amount × voxel size × vorticity, so it acts on the swirls the grid can hold and scales with the resolution. It adds no new motion where the smoke does not spin, and none where the spin is even, so smoke at rest stays at rest.

## Controls

- **Amount** is the strength of the push. 0 leaves the velocity exactly as it is. 0.5 by default.
- **Use Control Field** scales the push in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the push. A field the solve does not hold leaves the push at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the push a voxel gets, by its mapped Control Field value.
- **Export Guide Field** writes the vorticity magnitude into a scalar field of the solve named after the node with `_guide` appended, for example `PyroVortexConfine1_guide`. The PyroSolver adds it to its output after the fields its **Export Fields** list names, so VolumeVisualize can draw it. When the velocity voxels are larger than the scalar voxels, each scalar voxel takes the value of the velocity voxel that holds its centre. Renaming the node solves the simulation again. Off by default.
