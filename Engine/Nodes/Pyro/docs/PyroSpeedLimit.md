# PyroSpeedLimit

PyroSpeedLimit is a pyro microsolver that keeps the smoke under a maximum speed. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers, usually after the forces whose speed it should cap. Its controls are read at every substep, so animated values change within a frame.

Each substep, this node measures the speed at the centre of every velocity voxel and works out how much to slow it down. The solver stores the velocity on the voxel faces, so each face takes the stronger slowdown of the two voxels it separates. That way no voxel centre moves faster than **Max Speed** after the step, also at the edge of the simulated region where the wind flows in, as long as the wind itself is no faster than Max Speed. The speed is measured generously, so velocity well under the limit and away from faster voxels is left exactly as it is, while a slow voxel beside a fast one slows with it. Soft mode starts easing at half the limit. The node never starts motion.

## Controls

- **Max Speed** is the fastest the smoke may move, in world units per second. 5 by default.
- **Mode** picks how velocity over the limit slows down. **Clamp** scales it down to Max Speed. **Soft** leaves speeds up to half of Max Speed as they are and eases faster ones towards Max Speed, which they never reach. Clamp by default.
- **Use Control Field** scales the slowdown in each voxel by **Control Field**: 0 leaves the velocity as it is, 1 limits it fully. Off by default.
- **Control Field** is the scalar field that scales the slowdown. A field the solve does not hold leaves the limit at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the slowdown a voxel gets, by its mapped Control Field value.
