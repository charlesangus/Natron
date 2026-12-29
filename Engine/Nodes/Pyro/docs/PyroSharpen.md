# PyroSharpen

PyroSharpen is a pyro microsolver that keeps the smoke's detail crisp. Chain it on the **Forces** input of a PyroSolver, alone or with other microsolvers. Its controls are read at every substep, so animated values change within a frame.

Advection blurs the fields a little at every substep. Each substep, this node blurs each listed field with a gaussian of standard deviation **Radius**, then adds Amount × substep length times the difference between the field and its blur back to the field. Detail finer than Radius gets stronger, broad shapes stay as they are. The velocity is sharpened one component at a time, on the faces where the solver stores it. It does not start motion: smoke at rest stays at rest.

## Controls

- **Fields** lists the fields to sharpen, separated by spaces: scalar fields such as density, vector fields such as Cd, and vel for the velocity. A field the solve does not hold is left out, and the solver says so. density vel by default.
- **Amount** is how fast the fields sharpen, per second. 0 leaves the fields exactly as they are. 1 by default.
- **Radius** is the standard deviation, in world units, of the blur detail is measured against. 0.1 by default.
- **Threshold** sharpens only voxels of scalar fields and velocity components that differ from their blur by more than this, so flat areas and noise stay as they are. 0 sharpens everywhere. 0 by default.
- **Color Threshold** is the same for vector fields such as Cd, measured as the length of the difference. 0 by default.
- **Use Control Field** scales the sharpening in each voxel by **Control Field**. Off by default.
- **Control Field** is the scalar field that scales the sharpening. A field the solve does not hold leaves the sharpening at full strength, and the solver says so. density by default.
- **Control Range** is the pair of Control Field values mapped to 0 and 1. Values outside are clamped. With both equal, values from the first one up map to 1 and the rest to 0. (0, 1) by default.
- **Compute Control Range** sets Control Range to the smallest and largest value of Control Field in the last frame the downstream PyroSolver solved and holds in memory.
- **Remap Control Field** passes the mapped value through **Control Ramp**. Off uses it as it is.
- **Control Ramp** is the share of the sharpening a voxel gets, by its mapped Control Field value.
