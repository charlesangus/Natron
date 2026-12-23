# VDBActivate

Tolerance: none recorded.

VDBActivate edits which voxels of the VDB primitives on its Source input are active. It can activate the voxels in a world-space box or in the active voxels of a VDB on its Reference input, clip a grid to that region, deactivate the voxels whose value is below a threshold or close to the background, and prune the inactive regions into tiles so they take no memory. Use it to trim a simulation's output to the part the shot sees, to drop near-empty voxels before writing a cache, or to give a grid room to grow before a filter. Voxel values are kept where voxels stay active; voxels made inactive take the background.

## Inputs

- **Source** is the geometry holding the VDBs to edit. Other geometry passes through untouched.
- **Reference** is optional geometry holding the VDB whose active voxels are the region in Reference mode.

## Parameters

- **Group** chooses the VDB primitives to edit by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Region** is the region Region Operation uses. **None** skips the region step; **Bounds** is the voxels whose centres lie in the box from Bounds Min to Bounds Max; **Reference** is the active voxels of the Reference VDB, voxel for voxel when both grids share their voxels, and otherwise every voxel whose centre lies in the box of an active reference voxel. None by default.
- **Region Operation** is what the region does. **Activate** makes its voxels active and leaves the others as they are; **Clip** makes the voxels outside it inactive; **Activate And Clip** makes the active voxels exactly the region. Newly active voxels keep the value they held, usually the background. Activate by default.
- **Bounds Min** and **Bounds Max** are the corners of the Bounds box in world units. Bounds Min may not be above Bounds Max on any axis; the node fails if it is. -1 and 1 on every axis by default.
- **Reference VDB** picks the VDB on the Reference input by name pattern; the first that matches is used. The node fails in Reference mode when none matches. `*` by default.
- **Cull** makes the active voxels whose value, or vector length for vector grids, is below Cull Threshold inactive, taking the background. SDFs and bool grids are left as they are, with a note. Off by default.
- **Cull Threshold** is the value voxels are culled below. 0.001 by default.
- **Deactivate Background** makes the active voxels within Background Tolerance of the background inactive. Bool grids are left as they are. Off by default.
- **Background Tolerance** is how far, per component for vectors, a value may be from the background and still count as background. 0 by default.
- **Prune** collapses inactive regions into background tiles after the other steps. An SDF's inactive regions take the outside background, or its negative inside the surface. On by default.

The steps run in the order listed: region, cull, background, prune.
