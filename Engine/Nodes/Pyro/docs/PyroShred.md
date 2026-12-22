# PyroShred

PyroShred is a pyro microsolver that tears the smoke into wisps. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep stretches or squashes the velocity along the gradient of Threshold Field: below Threshold Range the part of the velocity along the gradient grows, above it it shrinks, blending linearly between. A noise modulates the strength between none and twice the Amount, and the change in one substep is clamped so the velocity along the gradient never reverses or more than doubles. A sharper field gives finer shredding, since the stretch and squash zones narrow. Where the field has no gradient, and everywhere when the solve does not hold the field, shredding does nothing. It only reshapes motion already there, so it does not set still smoke moving. The noise follows the simulation's absolute time, not the substep, so the substeps of a frame and a simulation resumed from a checkpoint see the same noise.

Two PyroShred nodes with the same **Seed** draw exactly the same noise, so their pushes line up instead of adding detail. Give each node its own seed.

## Controls

- **Amount** is the fraction of the velocity along the gradient added or removed per second, before the noise and the control weight. 0, the default, turns it off.
- **Mode** is the kind of noise: **Continuous**, smooth fractal noise that drifts over time (the default), or **Block-Based**, noise constant over cubes, in layers from Block Size down to finer blocks, each block drawing a new value once per Pulse Length. In Continuous mode the noise's largest features are 1 world unit across.
- **Block Size** is, in Block-Based mode, the edge of the largest blocks, in world units. Below one voxel, one voxel is used and the solver says so. 0.25 by default.
- **Roughness** is how strong each finer octave or block layer is next to the one before: 0 keeps only the first, 1 weighs them all the same. 0.5 by default.
- **Pulse Length** is the seconds the noise takes to change: continuous noise drifts by one noise cell, and block noise draws new values. 1 by default.
- **Max Octaves** is how many octaves, or block layers, from coarse to fine. Block layers smaller than a voxel are left out. 3 by default.
- **Lacunarity** is how much finer each octave or block layer is than the one before. 2 by default.
- **Seed** picks another noise pattern of the same look. 2 by default.
- **Threshold Field** is the scalar field the shredding stretches and squashes across. temperature by default.
- **Threshold Range** is where the shredding turns from stretching to squashing: at or below the first value it stretches, at or above the second it squashes. A first value above the second reverses them. (0, 1) by default.
- **Use Control Field** scales the shredding in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the shredding. A field the solve does not hold leaves the shredding at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the shredding a voxel gets, by its mapped Control Field value.
- **Export Guide Field** writes the mask the shredding applies, from 1 where it stretches to -1 where it squashes, times the control weight, and 0 where the field has no gradient, into a scalar field of the solve named after the node with `_guide` appended, for example `PyroShred1_guide`. The PyroSolver adds it to its output after its **Export Fields**, so VolumeVisualize can draw it. The guide may not name Threshold Field or Control Field. Renaming the node solves the simulation again. Off by default.
