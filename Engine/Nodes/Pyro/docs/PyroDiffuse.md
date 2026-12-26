# PyroDiffuse

PyroDiffuse is a pyro microsolver that spreads fields of the smoke to the neighbouring voxels, so heat conducts and colour blurs. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep solves the diffusion of each listed field implicitly, so any rate stays stable. Peaks drop and spread while the total amount of the field stays the same. A vector field diffuses each component. A field the solve does not hold is left alone and never created, and the solver's message names it. With no rows, or every rate at 0, the node does nothing.

Over a second, a rate of k spreads a point of a field by a standard deviation of √(2k) world units along each axis. To blur a field such as Cd by s world units per second, list it with a rate of s²/2.

## Controls

- **Fields To Diffuse** is how many fields the node spreads, each in its own **Diffuse** group. 1 by default.
- **Field** is the scalar or vector field the row spreads. Several names, separated by spaces, spread each of them at the row's rate. An empty name skips the row. temperature in the first row, empty after that.
- **Rate** is how fast the field spreads, in world units squared per second. 0 leaves the field where the smoke carries it. 0 by default.
- **Tolerance** is how closely each diffusion solve converges, relative to the largest value solved for. Smaller is more exact and slower. 0.00001 by default.
- **Max Iterations** is the most iterations each diffusion solve runs before it stops, converged or not. 50 by default.
- **Stencil Field** names a scalar field that limits the diffusion to the voxels where it is open. Closed voxels keep their values and nothing flows between them and the open ones, so the total over the open voxels is kept. Above 0.5 is open; at or below is closed. A field the solve does not hold, or a vector field, leaves the step running everywhere, and the solver says so. Empty by default, which runs everywhere.
