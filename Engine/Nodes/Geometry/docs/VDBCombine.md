# VDBCombine

Tolerance: none recorded.

VDBCombine combines the VDB primitives of its A input with those of its B input voxel by voxel. It adds, subtracts or blends density and other values, takes the union, intersection or difference of signed distance fields (SDFs), or combines which voxels are active. Each result replaces its A grid and keeps its name; other geometry on A passes through unchanged, and the B input's does not reach the output.

When B is not connected, the B grids come from the A input itself, from the VDB primitives outside Group A, and those combined into an A grid are removed from the output.

When the two grids lie on different voxels, one is resampled onto the other's first, as **Resample** says. A B grid of another value type is converted to A's type.

## Inputs

- **A** is the geometry holding the grids combined into.
- **B** is optional geometry holding the grids combined into them.

## Parameters

- **Group A** chooses the VDB primitives of A to combine into by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Group B** chooses the VDB primitives of B by name, in the same way. `*` by default.
- **Flatten B Into A** combines every grid of Group B in turn into the first grid of Group A, flattening many grids into one. The other A grids are left as they are, with a warning. Off by default.
- **Combine Pairs** combines each A grid with the B grid of the same name; A grids without one are left as they are. Off, each A grid is combined with the first B grid. Hidden while Flatten B Into A is on. On by default.
- **Operation** chooses how each voxel active in either grid is combined:
  - **Copy A** keeps A, and **Copy B** takes B in its place.
  - **Invert A** negates A.
  - **Add**, **Subtract**, **Multiply** and **Divide** compute A + B, A − B, A × B and A ÷ B.
  - **Maximum** and **Minimum** take the larger or smaller of A and B.
  - **(1 - A) * B** keeps B where A is thin, cutting A out of a fog volume softly.
  - **A + (1 - A) * B** merges two fog volumes without going above 1 where both are dense.
  - **SDF Union**, **SDF Intersection** and **SDF Difference** combine two SDFs into the surface of their union, of their overlap, or of A with B removed. Both grids must be float or double SDFs: when either holds other values, the A grid is left as it is with a note, and a float or double grid that is not marked as a level set, on either input, makes the node show an error.
  - **Replace A With Active B** copies B's active voxels over A.
  - **Activity Union**, **Activity Intersection** and **Activity Difference** keep A's values and make active the voxels active in either grid, in both, or in A but not B.
  SDF Union by default.
- **A Multiplier** scales A's values, and its background, before the operation. 1 by default.
- **B Multiplier** scales B's values, and its background, before the operation. 1 by default.
- **Resample** chooses which grid moves when A and B lie on different voxels:
  - **Off** combines voxel by voxel as the grids are, with a warning.
  - **B To Match A** resamples B onto A's voxels.
  - **A To Match B** resamples A onto B's voxels.
  - **Higher Res To Match Lower Res** resamples the grid with the smaller voxels.
  - **Lower Res To Match Higher Res** resamples the grid with the larger voxels.
  SDFs are rebuilt with the same band width in voxels; other grids are sampled. B To Match A by default.
- **Interpolation** chooses how a resampled grid that is not an SDF is sampled: **Point**, **Linear** or **Quadratic**. Integer grids always take the closest voxel's value. Linear by default.
- **Prune Degenerate Tiles**, for the SDF operations, makes inactive the tiles where the two surfaces cancel exactly, which would otherwise leave ghost bands. It needs Prune, and is hidden while Prune is off. Off by default.
- **Deactivate Background** makes active voxels of the result whose values are within **Deactivate Tolerance** of its background inactive. Off by default, with a tolerance of 0.
- **Prune** collapses regions of the result whose values agree within **Prune Tolerance** into tiles, saving memory. For the SDF operations it also resets the inactive regions of the result to the background, outside or inside. Off, the SDF operations keep every voxel they leave. On by default, with a tolerance of 0.
- **Signed Flood Fill** gives the inactive values of an SDF result the sign of the side of the surface they are on, so that inside reads as inside. Off by default.

Float, double, integer and vector grids can be combined. Other grids are left as they are, with a note.
