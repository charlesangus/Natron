# VolumeWrangle

Tolerance: none recorded.

VolumeWrangle runs a snippet of the geometry kernel language once for every active voxel of the VDB primitives on its Source input. The snippet reads and writes the grids by name: `@density` is the value of the grid named density at the voxel being run. The language is the one GeoWrangle runs; its help page describes the statements, types and language functions.

Written grids are copies, so the input is never changed, and every grid is read as the input holds it. A snippet that reads a neighbouring voxel sees the value from before the run, not one the run has already written, so the result does not depend on how many threads run it. Other geometry, and VDB primitives the group leaves out, pass through unchanged.

## Inputs

- **Source** is the geometry holding the VDB primitives to run over.
- **Second** is optional geometry the snippet reads as input 1, through `volumesample(1, ...)` and `@opinput1_name`.

## Parameters

- **Group** chooses the VDB primitives the snippet binds, by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` or blank binds every one. A VDB primitive without a name binds as density. When several bound primitives share a name, only the first is bound and the node shows a warning.
- **Bind Each To Density** runs the snippet once per bound VDB primitive, over that primitive's active voxels, with only it bound and named density. One snippet then applies to many grids. Off by default.
- **Snippet** is the code to run. An empty snippet passes the input through.
- **Grids To Write** chooses, by name as for Group, the grids the snippet may write. Writing any other grid is an error. `*` by default.
- **Create Missing Grids** lets the snippet write a grid that no bound primitive holds: the grid is created, as a float, int or vector grid by the type the snippet gives it, on the voxels of the run, starting at zero. When off, such a write is an error that names the grid. Off by default.
- **Iterate Over** chooses, by name, the bound grids whose active voxels together the snippet runs over. Blank runs over the active voxels of the grids the snippet writes, or of every bound grid when it writes none that exists. Ignored with Bind Each To Density.
- **Activate** chooses how writing changes which voxels are active:
  - **None** leaves the active voxels of written grids as they were. A voxel the run visits that is inactive in a written grid keeps its value.
  - **By Value** writes every voxel the run visits and makes it active unless its new value is the grid's background value.
- **Signed Flood Fill** sets, once the run is done, the inactive voxels of written signed distance fields to plus or minus their background, by which side of the surface they lie on. Turn it on after a snippet moves a surface. Off by default.
- **Create Parameters** adds a user parameter for each name the snippet reads with a ch function that the node does not have yet.

## Grids

`@name` binds the grid named name on the Source input. A float or double grid reads as a float, an integer or bool grid as an int, and a vector grid as a vector. A vector grid needs the `v@` prefix, as in `v@vel`, unless its name is one the language already treats as a vector. Reading a grid that is not bound gives zero.

The grids the run visits and the grids it writes must have the same voxels: the same voxel size, orientation and origin. A grid read with other voxels is sampled at the voxel's position.

`@opinput1_name` reads the grid named name on the Second input at the voxel's position. It cannot be written.

## Builtin variables

All are read-only.

- `@P` is the centre of the voxel, in world space.
- `@ix`, `@iy` and `@iz` are the voxel's index.
- `@resx`, `@resy` and `@resz` are the size, in voxels, of the bounds of every voxel the run visits, across all the grids it iterates over.
- `@dPdx`, `@dPdy` and `@dPdz` are one voxel step along each index axis, in world space.
- `@center` is the world-space centre of those bounds.
- `@primnum` is the primitive number of the first grid the run iterates over.
- `@Frame`, `@Time` and `@TimeInc` are the frame, the time in seconds and the seconds one step covers.

## Volume functions

The input and grid arguments must be literals. The grid is given by name, or by primitive number. A grid that does not exist reads as zero.

- `volumesample(input, grid, P)` samples the grid at the world position P, blending the eight closest voxels. Integer and bool grids take the closest voxel. It gives a float, or a vector for a vector grid.
- `volumesamplev(input, grid, P)` is the vector form.
- `volumegradient(input, grid, P)` is the world-space gradient of a scalar grid at P.
- `volumeindex(input, grid, ijk)` is the value of the voxel at the index ijk, rounded to whole voxels.
- `volumeindexv(input, grid, ijk)` is the vector form.
- `volumepostoindex(input, grid, P)` is the world position P in the grid's index space.
- `volumeindextopos(input, grid, ijk)` is the world position of the index ijk.

## Parameter functions

`ch`, `chf`, `chi`, `chv`, `chs` and `chramp` read the node's user parameters, as in GeoWrangle.

## Example

Fade the density with height and add the Second input's smoke:

```
@density *= 1 - clamp(@P.y / 4, 0, 1);
@density += volumesample(1, "density", @P);
```
