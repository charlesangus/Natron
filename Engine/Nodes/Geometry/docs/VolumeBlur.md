# VolumeBlur

Tolerance: none recorded.

VolumeBlur blurs the volumes held in VDB primitives, such as density, temperature or colour, with a box or Gaussian filter. Vector grids are blurred one component at a time. The blur runs along x, then y, then z, and reads only active voxels: inactive ones count as the grid's background. The input's active voxels stay active, and the blur activates the voxels it spreads values into, so a blurred volume grows by the radius times the iterations. Each grid becomes a new grid that keeps its name, class, transform and other metadata; other geometry passes through unchanged, and so do VDB primitives the group leaves out.

Grids of float or double numbers, and of float or double vectors, are blurred. Signed distance fields (SDFs) are left as they are, because a blur would stop them being distances: VDBSmoothSDF smooths them. Grids of other values are left as they are too. The node warns when the group names such a grid exactly, and notes it in its info otherwise. Grids with no active voxels pass through.

## Inputs

- **Source** is the geometry holding the volumes.
- **Mask** is optional geometry holding a VDB that limits where the blur shows.

## Parameters

- **Group** chooses the VDB primitives to blur by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Use Alpha Mask** blends the blurred values with the input's by a VDB on the Mask input. Off by default.
- **Alpha Mask** chooses that VDB by name pattern; the first that matches is used. It must hold one number per voxel, from 0 to 1. Without one, or with a vector grid, the node warns and blurs everywhere. `*` by default.
- **Filter Type** chooses how the voxels within the radius are weighted:
  - **Box** weighs every voxel the same; with a fractional radius the last voxel on each side counts partly, so the blur changes smoothly with the radius.
  - **Gaussian** weighs voxels less the further they are, with a standard deviation of a third of the radius.
  Gaussian by default.
- **Radius** is how far the blur reaches on each side of a voxel. 0 leaves the grids as they are. 1 by default.
- **Radius Units** chooses what Radius counts:
  - **Voxels** counts voxels along each axis of the grid.
  - **World** is a distance in world units, so grids of different voxel sizes are blurred over the same extent and voxels that are not cubes are blurred evenly.
  Voxels by default.
- **Iterations** is how many times the blur runs, each on the result of the last. 0 leaves the grids as they are. 1 by default.
- **Invert Alpha Mask** blurs where the mask is low instead of where it is high. Off by default.
- **Min Mask Cutoff** is the mask value at or below which voxels keep the input's values. 0 by default.
- **Max Mask Cutoff** is the mask value at or above which voxels take the blurred values fully; values between the cutoffs blend smoothly. It must be above Min Mask Cutoff, or the node shows an error. 1 by default.
- **Use Gpu** says where to filter. **Auto** uses the GPU for grids of 65536 active voxels or more, **On** always uses it when there is one and warns when there is none, **Off** never does. A grid the GPU cannot hold, or fails on, is filtered on the CPU with a note. Default Auto.
