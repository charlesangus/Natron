# VDBReshapeSDF

Tolerance: none recorded.

VDBReshapeSDF grows or shrinks the surfaces of signed distance fields (SDFs) held in VDB primitives by a distance. Dilate moves each surface outward and Erode moves it inward; Open erodes then dilates, removing thin parts and small pieces, and Close dilates then erodes, filling narrow gaps and small holes. Each grid is reshaped on a copy, which keeps its name; other geometry passes through unchanged, and so do VDB primitives the group leaves out.

Only float and double grids marked as level sets are reshaped. Other grids are left as they are: the node warns when the group names one exactly, and notes it in its info otherwise.

## Inputs

- **Source** is the geometry holding the SDFs.
- **Mask** is optional geometry holding a VDB that scales how far the surface moves per voxel.

## Parameters

- **Group** chooses the VDB primitives to reshape by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Use Alpha Mask** scales how far the surface moves by a VDB on the Mask input. Off by default.
- **Alpha Mask** chooses that VDB by name pattern; the first that matches is used. It must hold one number per voxel, from 0 to 1. Without one, or with a vector grid, the node warns and filters everywhere. `*` by default.
- **Operation** is **Dilate**, **Erode**, **Open** or **Close**, as above. Dilate by default.
- **Assume Uniform Scaling** filters grids whose voxels are not cubes as if they were, taking the voxel width along x. Off, such grids are left as they are and the node notes them. Off by default.
- **Use World Space For Offset** gives the distance in world units with **World Offset** instead of in voxels with **Voxel Offset**. Off by default.
- **Voxel Offset** is the distance the surface moves, in voxels. 1 by default.
- **World Offset** is the distance the surface moves, in world units. 0.1 by default.
- **Renorm Accuracy** is the accuracy of the scheme that keeps the field a true distance field as the surface moves: **First Order**, **Second Order**, **Third Order**, **Fifth Order WENO** or **Fifth Order HJ WENO**. Higher orders keep sharp features better and are slower. First Order by default.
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
