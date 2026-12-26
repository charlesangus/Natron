# PyroShred

PyroShred is a pyro microsolver that tears the smoke into wisps across its temperature. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep stretches or squashes the part of the velocity along the gradient of Temperature Field. Below Temperature Threshold that part grows, by Stretch; above it, it shrinks, by Squash; across Threshold Width, centred on the threshold, one blends into the other, and exactly at the threshold nothing changes. The change in one substep is Amount × the stretch or squash × the control weight × the gradient's length, capped at Clip Gradient, × the substep's length, clamped so the velocity along the gradient never reverses or more than doubles. Cool smoke at the edge of a hot plume is pulled out into thin sheets while the hot core is pressed together, which breaks the plume's outline into wisps. Where the temperature has no gradient, and everywhere when the solve does not hold Temperature Field, shredding does nothing. It only reshapes motion already there, so it does not set still smoke moving, and it draws no noise.

**Modify Temperature** lets the motion move the temperature the shredding follows. Each voxel reads the temperature Temp Influence Rate × the velocity × the substep's length upstream, and the gradient is taken from that shifted temperature, so the shredding runs ahead of the flow. With **Shift Gradient Only** the shifted temperature is used for the gradient and dropped; with **Shift Temperature** it also replaces the temperature after the substep. Whether a voxel stretches or squashes always follows the temperature before the shift.

## Controls

- **Amount** is the fraction of the velocity along the gradient added or removed per second, for each unit of gradient up to Clip Gradient, before Stretch, Squash and the control weight. 0, the default, turns it off.
- **Temperature Field** is the scalar field the shredding stretches and squashes across, along its gradient. Where the solve does not hold it, shredding does nothing and the solver says so. temperature by default.
- **Temperature Threshold** is the temperature where shredding turns from stretching, below it, to squashing, above it. 0.2 by default.
- **Threshold Width** is the temperature span, centred on Temperature Threshold, over which the stretch blends into the squash. 0 switches straight from one to the other. 0.1 by default.
- **Squash** is the strength of the squash above the threshold, times Amount. 1 by default.
- **Stretch** is the strength of the stretch below the threshold, times Amount. 1 by default.
- **Clip Gradient** is the temperature gradient, in temperature per world unit, beyond which a steeper gradient shreds no harder. 1 by default.
- **Modify Temperature** is **Off** (the default), **Shift Gradient Only** or **Shift Temperature**, as described above.
- **Temp Influence Rate** is, with Modify Temperature on, the fraction of the velocity, per second, the temperature is shifted back along. Disabled while Modify Temperature is Off. 0.1 by default.
- **Use Control Field** scales the shredding in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the shredding. A field the solve does not hold leaves the shredding at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the shredding a voxel gets, by its mapped Control Field value.
- **Export Guide Field** writes the mask the shredding applies, from Stretch where it stretches to minus Squash where it squashes, times the control weight, and 0 where the temperature has no gradient, into a scalar field of the solve named after the node with `_guide` appended, for example `PyroShred1_guide`. The PyroSolver adds it to its output after its **Export Fields**, so VolumeVisualize can draw it. The guide may not name Temperature Field or Control Field. Renaming the node solves the simulation again. Off by default.
