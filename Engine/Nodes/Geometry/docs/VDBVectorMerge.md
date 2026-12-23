# VDBVectorMerge

Tolerance: none recorded.

VDBVectorMerge merges scalar VDB primitives named `<name>.x`, `<name>.y` and `<name>.z` on its Source input into one vector VDB named `<name>`: `vel.x`, `vel.y` and `vel.z` become `vel`. Use it after editing components that VDBVectorSplit took apart, or to build a velocity field from three scalar grids written by another tool. Splitting a grid and merging it again gives back the same values, topology and transform.

The vector grid takes the `.x` grid's place, transform and metadata. Its active voxels are the union of the three components' active voxels, and each value is made of the three components' values there, active or not; the background is made of their backgrounds. A `.y` or `.z` grid whose transform differs from the `.x` grid's is first resampled into the `.x` grid's voxels, with linear interpolation, and the node notes it. The vector holds doubles when any component does, integers when all three hold int32 values, and floats otherwise.

## Inputs

- **Source** is the geometry holding the component VDBs. Other geometry passes through untouched.

## Parameters

- **Group** chooses the vectors to make, matched against `<name>`, the component names without `.x`, `.y` or `.z`. It takes space-separated patterns, with `^` in front of one to leave out what it matches. A name it picks that lacks a component, or whose components are not float, double or int32 grids, is left as it is, with a warning when named exactly and a note otherwise. `*` by default.
- **Vector Type** tells tools that transform the vector VDB how to treat its values. **Invariant** values, such as colours, do not change; **Covariant** ones, such as gradients, use the inverse transpose of the transform; **Covariant Normalize** ones, such as normals, are normalized again afterwards; **Contravariant Relative** ones, such as velocities, use the transform without its translation; **Contravariant Absolute** ones, such as positions, use all of it. Invariant by default.
- **Keep Components** keeps the `.y` and `.z` VDBs beside the vector. The `.x` primitive always becomes the vector. Off by default.
