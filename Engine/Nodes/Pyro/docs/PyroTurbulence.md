# PyroTurbulence

PyroTurbulence is a pyro microsolver that swirls the smoke with divergence-free curl noise. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Each substep adds Amount × weight × the curl of a noise at each velocity face, the weight being the product of the threshold weight and the control weight there. Curl noise has no divergence, so it swirls the smoke without pushing it apart. The noise follows the simulation's absolute time, not the substep, so the substeps of a frame and a simulation resumed from a checkpoint see the same noise.

Two PyroTurbulence nodes with the same **Seed** draw exactly the same noise, so their pushes line up instead of adding detail. Give each node its own seed.

## Controls

- **Amount** is the push, in world units per second squared. 0, the default, turns it off.
- **Scale** is the size of the largest swirls, in world units. 0.4 by default.
- **Grain** is how strong each finer octave is next to the one before: 0 keeps only the first, smooth swirls, 1 weighs them all the same, the finest grain. 0.5 by default.
- **Attenuation** raises the noise the swirls are drawn from to this power, keeping its sign, before the curl is taken. 1, the default, leaves it as it is. Above 1 quietens the weak swirls more than the strong ones, so the turbulence gathers into fewer, stronger eddies. Below 1 gathers the swirl into thin, intense sheets where the noise changes sign, and very low values give near-discontinuous bursts along them. The curl of the attenuated noise still has no divergence. At least 0.01.
- **Pulse Length** is the seconds the noise takes to drift by one noise cell. 1 by default.
- **Max Octaves** is how many octaves of noise, from coarse to fine. 3 by default.
- **Seed** picks another noise pattern of the same look. 1 by default.
- **Threshold Field** is the scalar field that weighs the turbulence voxel by voxel through Threshold Range. A field the solve does not hold leaves it at full strength, and the solver says so. density by default.
- **Threshold Range** is, with Use As Range on, the pair of Threshold Field values mapped to no and to full turbulence, clamped between. With it off, the turbulence is full wherever the field is above the first value and none elsewhere. (0, 1) by default.
- **Use As Range** ramps the turbulence across Threshold Range. Off by default.
- **Use Control Field** scales the turbulence in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the turbulence. A field the solve does not hold leaves the turbulence at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the turbulence a voxel gets, by its mapped Control Field value.
- **Export Guide Field** writes the mask the turbulence applies, the threshold weight times the control weight, into a scalar field of the solve named after the node with `_guide` appended, for example `PyroTurbulence1_guide`. The PyroSolver adds it to its output after its **Export Fields**, so VolumeVisualize can draw it. The guide may not name Threshold Field or Control Field. Renaming the node solves the simulation again. Off by default.
