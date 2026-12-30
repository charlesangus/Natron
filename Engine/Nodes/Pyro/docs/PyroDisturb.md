# PyroDisturb

PyroDisturb is a pyro microsolver that pushes the smoke about by noise, breaking smooth regions into small irregular detail. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep adds Amount × weight × n to the velocity, n being a vector noise at each velocity face and the weight the product of the threshold weight and the control weight there. The noise follows the simulation's absolute time, not the substep, so the substeps of a frame and a simulation resumed from a checkpoint see the same noise.

With **Rotational Force** on, the noise turns the velocity instead of pushing it: each face takes the velocity there, u, adds Amount × weight × n × dt to it, and keeps the result's direction at u's speed. Still air stays still and moving smoke breaks up without speeding up, so the push can be strong without blowing the simulation apart. Set Threshold Field to `flame`, with a Threshold Range such as (0, 0.1), to shred fire: the flame front tears into tongues while the smoke around it is left alone. The speed is kept at each face separately, from the velocity sampled there, so where neighbouring faces turn by different amounts the speed of the whole velocity at a voxel can drift a little from where it started.

Two PyroDisturb nodes with the same **Seed** draw exactly the same noise, so their pushes line up instead of adding detail. Give each node its own seed.

## Controls

- **Amount** is the push, in world units per second squared. 0, the default, turns it off.
- **Rotational Force** turns the velocity toward the noise at its own speed instead of adding the noise to it, as described above. Off by default.
- **Mode** is the kind of noise: **Continuous**, smooth fractal noise that drifts over time (the default), or **Block-Based**, noise constant over cubes, in layers from Block Size down to finer blocks, each block drawing a new value once per Pulse Length.
- **Scale** is, in Continuous mode, the size of the largest noise features, in world units. 1 by default.
- **Block Size** is, in Block-Based mode, the edge of the largest blocks, in world units. Below one voxel, one voxel is used and the solver says so. 0.25 by default.
- **Roughness** is how strong each finer octave or block layer is next to the one before: 0 keeps only the first, 1 weighs them all the same. 0.5 by default.
- **Pulse Length** is the seconds the noise takes to change: continuous noise drifts by one noise cell, and block noise draws new values. 1 by default.
- **Max Octaves** is how many octaves, or block layers, from coarse to fine. Block layers smaller than a voxel are left out. 3 by default.
- **Lacunarity** is how much finer each octave or block layer is than the one before. 2 by default.
- **Seed** picks another noise pattern of the same look. 0 by default.
- **Threshold Field** is the scalar field that weighs the disturbance voxel by voxel through Threshold Range. A field the solve does not hold leaves it at full strength, and the solver says so. density by default.
- **Threshold Range** is the pair of Threshold Field values mapped to no and to full disturbance, clamped between. A first value above the second weighs low values; with both equal, values from the first one up give full disturbance. The default, (0.05, 0), disturbs thin smoke at the edges and leaves dense smoke alone.
- **Use Control Field** scales the disturbance in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the disturbance. A field the solve does not hold leaves the disturbance at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the disturbance a voxel gets, by its mapped Control Field value.
- **Export Guide Field** writes the mask the disturbance applies, the threshold weight times the control weight, into a scalar field of the solve named after the node with `_guide` appended, for example `PyroDisturb1_guide`. The PyroSolver adds it to its output after its **Export Fields**, so VolumeVisualize can draw it. The guide may not name Threshold Field or Control Field. Renaming the node solves the simulation again. Off by default.
