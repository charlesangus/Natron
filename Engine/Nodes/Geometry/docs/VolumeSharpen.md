# VolumeSharpen

Tolerance: none recorded.

VolumeSharpen sharpens the volumes held in VDB primitives, such as density, temperature or colour, by pushing each voxel away from a blur of its neighbours: the result is the value plus Amount times its difference from the blur. Voxels that differ from the blur by no more than the threshold keep their values. Vector grids are sharpened one component at a time, with the threshold applied to the length of the difference. Only active voxels are read, inactive ones counting as the grid's background, and the active voxels stay as they were. Each grid becomes a new grid that keeps its name, class, transform and other metadata; other geometry passes through unchanged, and so do VDB primitives the group leaves out.

Grids of float or double numbers, and of float or double vectors, are sharpened. Signed distance fields (SDFs) are left as they are, because sharpening would stop them being distances. Grids of other values are left as they are too. The node warns when the group names such a grid exactly, and notes it in its info otherwise. Grids with no active voxels pass through.

## Inputs

- **Source** is the geometry holding the volumes.
- **Mask** is optional geometry holding a VDB that limits where the sharpening shows.

## Parameters

- **Group** chooses the VDB primitives to sharpen by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Use Alpha Mask** blends the sharpened values with the input's by a VDB on the Mask input. Off by default.
- **Alpha Mask** chooses that VDB by name pattern; the first that matches is used. It must hold one number per voxel, from 0 to 1. Without one, or with a vector grid, the node warns and sharpens everywhere. `*` by default.
- **Filter Type** chooses the blur each voxel is pushed away from:
  - **Box** weighs every voxel within the radius the same.
  - **Gaussian** weighs voxels less the further they are, with a standard deviation of a third of the radius.
  Gaussian by default.
- **Radius** is the radius of that blur; larger radii sharpen broader features. 0 leaves the grids as they are. 1 by default.
- **Radius Units** chooses what Radius counts:
  - **Voxels** counts voxels along each axis of the grid.
  - **World** is a distance in world units.
  Voxels by default.
- **Iterations** is how many times the sharpening runs, each on the result of the last. 0 leaves the grids as they are. 1 by default.
- **Amount** is how far each voxel moves away from the blur, as a multiple of its difference from it. Negative values blur instead. 0 leaves the grids as they are. 1 by default.
- **Threshold** is the difference from the blur at or below which a voxel keeps its value, so noise in flat regions is not amplified. 0 by default.
- **Invert Alpha Mask** sharpens where the mask is low instead of where it is high. Off by default.
- **Min Mask Cutoff** is the mask value at or below which voxels keep the input's values. 0 by default.
- **Max Mask Cutoff** is the mask value at or above which voxels take the sharpened values fully; values between the cutoffs blend smoothly. It must be above Min Mask Cutoff, or the node shows an error. 1 by default.
- **Use Gpu** says where to filter. **Auto** uses the GPU for grids of 65536 active voxels or more, **On** always uses it when there is one and warns when there is none, **Off** never does. A grid the GPU cannot hold, or fails on, is filtered on the CPU with a note. Default Auto.
