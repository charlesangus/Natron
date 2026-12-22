# PyroFieldForce

PyroFieldForce is a pyro microsolver that accelerates the smoke by force volumes: vector volumes holding accelerations in world units per second squared. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

## Inputs

- **Input** takes the microsolver chain that runs before this node.
- **Force Volumes** takes geometry holding VDB volumes, such as a VDB file read or volumes built from geometry. PyroSolver evaluates it at the frame it solves and converts its volumes onto the simulation's tiles once for all the substeps of that frame. A volume that does not change over time is converted again only when the simulation's tiles change, so with fixed bounds it converts once for the whole simulation. The forces are read where the smoke is: outside a volume they are 0. With nothing connected the node does nothing, and the solver notes it.

## Controls

- **Mode** chooses how the forces act:
  - **Scaled** multiplies them by Density Field, so they move dense smoke and leave empty air alone.
  - **Absolute** applies them wherever they are, whatever the density.
  Absolute by default.
- **Scale** scales the forces. Negative values push the other way. 1 by default.
- **Density Field** is the field the forces are scaled by in the Scaled mode. `density` by default. Without that field the Scaled forces do nothing, and the solver notes it.
- **Volumes** names the volumes of Force Volumes to use, separated by spaces. A name is a vector volume, or else the three volumes `<name>.x`, `<name>.y` and `<name>.z`, so `vel` reads either a `vel` vector volume or `vel.x`, `vel.y` and `vel.z`. Several volumes add up. Names not found are noted. Empty, the default, takes every vector volume.
