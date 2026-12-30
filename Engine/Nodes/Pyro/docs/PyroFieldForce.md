# PyroFieldForce

PyroFieldForce is a pyro microsolver that accelerates the smoke by force volumes: volumes holding accelerations in world units per second squared, or with **Treat As Wind** target velocities in world units per second. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

## Getting started

The node pushes the smoke only with VDB volumes on its **Force Volumes** input; geometry such as a mesh or points does nothing until it is turned into volumes. A minimal network that pushes the smoke up inside a sphere:

1. A GeoPrimitive sphere into a PyroSource in the Volume Scatter mode, into a VolumeRasterizeAttributes rasterizing `density`.
2. A VolumeKernel after it, with **Create Missing Grids** on and the snippet `v@push = set(0, 5, 0);`, which writes a vector volume `push` of 5 units per second squared up wherever the sphere's density is.
3. That VolumeKernel into **Force Volumes** of a PyroFieldForce, chained on the **Forces** input of the PyroSolver.

The default empty **Volumes** takes every vector volume, so `push` acts as it is. To push with a scalar volume instead, such as a VolumeRasterizeAttributes `density`, put its name in **Volumes**: the smoke is then pushed along its gradient, toward higher values. When the node has nothing to push with, it says why in its own warning: nothing connected, no VDB volume on the input, only scalar volumes with an empty Volumes, or a name not found, with the names the input holds.

## Inputs

- **Input** takes the microsolver chain that runs before this node.
- **Force Volumes** takes geometry holding VDB volumes, such as a VDB file read or volumes built from geometry. PyroSolver evaluates it at the frame it solves and converts its volumes onto the simulation's tiles once for all the substeps of that frame. A volume that does not change over time is converted again only when the simulation's tiles change, so with fixed bounds it converts once for the whole simulation. The forces are read where the smoke is: outside a volume they are 0. With nothing connected the node does nothing, and it and the solver say so.

## Controls

- **Mode** chooses how the forces act:
  - **Scaled** multiplies them by Density Field, so they move dense smoke and leave empty air alone.
  - **Absolute** applies them wherever they are, whatever the density.
  Absolute by default.
- **Scale** scales the forces. Negative values push the other way. 1 by default.
- **Density Field** is the field the forces are scaled by in the Scaled mode. `density` by default. Without that field the Scaled forces do nothing, and the solver notes it.
- **Volumes** names the volumes of Force Volumes to use, separated by spaces. A name is a vector volume; else a scalar volume, which pushes along its gradient, from low values toward high ones, the gradient taken by central differences one voxel of the volume either side; or else the three volumes `<name>.x`, `<name>.y` and `<name>.z`, so `vel` reads either a `vel` vector volume or `vel.x`, `vel.y` and `vel.z`. Several volumes add up. Names not found are noted on the node, with the names Force Volumes holds. Empty, the default, takes every vector volume and leaves scalar volumes out, so a scalar volume pushes only when named here.
- **Treat As Wind** takes the volumes times Scale as a target velocity instead of an acceleration. Each substep the velocity `v` becomes `v·(1 - a) + a·Scale·(sum of the volumes)`, with `a = 1 - e^(-r·dt)`: it eases toward the target at the rate `r` and stops there, whatever the number of substeps. Outside every volume the target is 0, so the smoke there eases to rest. Off by default.
- **Join Speed** is the rate `r`, per second, at which Treat As Wind closes on the target. In the Absolute mode it is Join Speed; in the Scaled mode it is Join Speed times Density Field, clamped at 0, so empty air keeps its velocity. Shown only with Treat As Wind. 1 by default.
- **Stencil Field** names a scalar field that limits the forces to the velocity samples where it is open; closed samples keep their velocity, in both modes and with Treat As Wind. Above 0.5 is open; at or below is closed. A field the solve does not hold, or a vector field, leaves the step running everywhere, and the solver says so. Empty by default, which runs everywhere.
