# VDBSmoothSDF

Tolerance: none recorded.

VDBSmoothSDF smooths the surfaces of signed distance fields (SDFs) held in VDB primitives, removing bumps, noise and sharp edges while keeping the grids clean distance fields. Each filter runs the chosen number of times on a copy of the grid, which keeps its name; other geometry passes through unchanged, and so do VDB primitives the group leaves out.

Only float and double grids marked as level sets are smoothed. Other grids are left as they are: the node warns when the group names one exactly, and notes it in its info otherwise.

## Inputs

- **Source** is the geometry holding the SDFs.
- **Mask** is optional geometry holding a VDB that scales the smoothing per voxel.

## Parameters

- **Group** chooses the VDB primitives to smooth by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Use Alpha Mask** scales how far the surface moves by a VDB on the Mask input. Off by default.
- **Alpha Mask** chooses that VDB by name pattern; the first that matches is used. It must hold one number per voxel, from 0 to 1. Without one, or with a vector grid, the node warns and filters everywhere. `*` by default.
- **Operation** chooses the filter:
  - **Mean** averages each voxel over a cube of neighbours.
  - **Gaussian** blurs each voxel with a Gaussian over a cube of neighbours.
  - **Median** takes the median over a cube of neighbours, which removes spikes without letting them spread.
  - **Mean Curvature Flow** moves the surface along its normals by its mean curvature, flattening bumps and dents and leaving flat regions alone.
  - **Laplacian Flow** moves the surface along its normals by the Laplacian of the distances.
  Mean by default.
- **Assume Uniform Scaling** filters grids whose voxels are not cubes as if they were, taking the voxel width along x. Off, such grids are left as they are and the node notes them. Off by default.
- **Filter Voxel Radius** is the half-width of the cube Mean, Gaussian and Median read, in voxels: 1 reads 3 × 3 × 3 voxels. At least 1. 1 by default.
- **Iterations** is how many times the filter runs. 0 leaves the grids as they are. 1 by default.
- **Invert Alpha Mask** moves the surface where the mask is low instead of where it is high. Off by default.
- **Min Mask Cutoff** is the mask value at or below which the surface stays where it is. 0 by default.
- **Max Mask Cutoff** is the mask value at or above which the surface moves fully; values between the cutoffs move it partly. It must be above Min Mask Cutoff, or the node shows an error. 1 by default.
- **Trim** chooses which voxels beyond the narrow band are reset to the background once the surface has moved:
  - **None** keeps every voxel.
  - **Interior** trims voxels inside the surface.
  - **Exterior** trims voxels outside it.
  - **All** trims both, keeping the grid lean.
  All by default.

## In the 3D view

The 3D view shows an SDF as its surface: the polygons where the distance is zero, lit and shaded like other geometry. Picking them picks the VDB primitive. A volume that also holds a fog volume is still drawn as a volume. The surface is built in the background, and the volume's bounding box shows until it is ready. The viewer's **SDF Adaptivity** sets how far flat parts of the surface are simplified, 0.1 by default; grids of more than ten million active voxels are shown at 0.3 or coarser.

Renders do not change: USDRender gets the volume, whatever renderer it uses. To render the surface, turn the SDF into polygons with VDBConvert.
