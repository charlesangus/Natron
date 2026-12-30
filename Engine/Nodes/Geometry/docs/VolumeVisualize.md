# VolumeVisualize

Tolerance: none recorded.

VolumeVisualize draws the VDB primitives on its Source input as ordinary geometry, so a grid's values can be seen in the viewer: a coloured slice through the voxels, a point per active voxel, a line per vector, or the box around the active voxels. The input passes through with the guides added, unless Guides Only is on.

When several grids match Group, each gets its own guide. The first stays where its grid is; each next one is moved along X to sit beside the one before, so guides of grids that overlap do not cover each other. Every guide point carries the `guideGrid` attribute and every guide primitive the `name` attribute, both holding the grid's name, and every guide point carries the drawn value in `guideValue` and its colour in `Cd`.

A grid with no active voxels draws nothing, without a warning.

## Inputs

- **Source** is the geometry holding the VDB primitives.

## Parameters

- **Group** chooses the VDB primitives to draw by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` draws every one.
- **Mode** chooses what each grid is drawn as:
  - **Plane** draws a slice through the voxels, one coloured square per voxel, across the whole box of active voxels. Inactive voxels inside it show their background value. A signed distance field shows its sign: inside below the middle of Color Ramp, outside above it, its band spread around the middle. A vector grid shows the length of its vectors.
  - **Points** draws a point at the centre of every active voxel, coloured by its value, with `pscale` half a voxel. Vector grids are coloured by the length of their vectors.
  - **Vectors** draws a line from the centre of every active voxel along its vector, coloured by its length. A vector as long as the end of Range is drawn one voxel long; shorter ones are drawn shorter, and vectors at or below the start of Range are not drawn. Grids of scalar values draw nothing, and the node's info names them.
  - **Bounds** draws the box around the active voxels, in white, for grids of any type.
- **Plane Axis**, in Plane mode, is the index axis the slice faces, or the world axis with Override Divisions on. Z by default.
- **Plane Offset**, in Plane mode, is where the slice cuts along Plane Axis, from 0 at the first active voxel to 1 at the last. 0.5 by default.
- **Override Divisions**, in Plane, Points and Vectors modes, samples each grid on a lattice of Divisions cells spread over the world bounds of its active voxels, instead of once per voxel. Each cell takes the grid's value at its centre, interpolated between voxels for grids of floating point values and from the nearest voxel for integer and boolean grids. Cells whose centre is outside the active voxels draw nothing. Plane draws one square per cell of the two axes its slice spans; Points draws a point per cell with `pscale` half the smallest cell side; Vectors draws a line per cell, one smallest cell side long at the end of Range. Off by default.
- **Divisions** is the number of cells along world X, Y and Z with Override Divisions on. More cells than the grid has voxels samples between them. At least 1 each; 40 40 40 by default.
- **Range** gives the values at the start and the end of Color Ramp; values outside take the end colours. 0 to 1 by default. Signed distance fields ignore it.
- **Compute Range** sets Range to the smallest and the largest active value of the first grid Group matches, the lengths of the vectors for a vector grid. It reads the Source input at the current frame, from the cache when that frame was already drawn. The input and the values are computed in the background; pressing again restarts. When nothing is connected to Source, no grid matches Group, the grid holds bool or mask values, or it has no active voxel with a finite value, Range is kept and the node's info says why. It works on signed distance fields too, though they ignore Range.
- **Color Ramp** is the colours values are drawn with, from the start of Range on the left to its end on the right. Blue, cyan, green, yellow and red by default.
- **Guides Only** outputs only the guides, without the input geometry. Off by default.

Float, double, 32 and 64 bit integer, boolean and Vec3 float, double and 32 bit integer grids can be drawn in every mode they suit. Grids of other types draw only in Bounds mode, and the node's info names them.
