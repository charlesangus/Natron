# VDBAnalysis

Tolerance: none recorded.

VDBAnalysis computes a differential property of the VDB primitives on its Source input: the gradient, mean curvature, Laplacian or closest surface point of a scalar grid, or the divergence, curl, length or direction of a vector grid. Each result is a new grid with the source's voxels. The Min Max operator instead records the range of each grid's values on its primitive and leaves the grid alone. Other geometry passes through unchanged, and so do VDB primitives the group leaves out.

The gradient of a signed distance field (SDF) is its outward surface normal, unit length near the surface; its closest point grid holds, in each voxel, the world position of the closest point on the surface, for sticking points to it.

## Inputs

- **Source** is the geometry holding the grids to analyse.
- **Mask** is optional geometry holding a VDB whose active voxels bound where the results are computed.

## Parameters

- **Group** chooses the VDB primitives to analyse by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **Operator** chooses what to compute. Each label gives the value type the grid must hold and the one the result holds:
  - **Gradient (scalar -> vector)**
  - **Curvature (scalar -> scalar)**, the mean curvature.
  - **Laplacian (scalar -> scalar)**
  - **Closest Point (scalar -> vector)**, for SDFs.
  - **Divergence (vector -> scalar)**
  - **Curl (vector -> vector)**
  - **Magnitude (vector -> scalar)**, each vector's length.
  - **Normalize (vector -> vector)**, each vector divided by its length.
  - **Min Max (any -> attributes)** writes the smallest and largest active value of each grid as the float primitive attributes `<grid>_min` and `<grid>_max`, such as `density_min` and `density_max`, and leaves the grid as it is. Each active tile counts once, as one value; vector grids give the range of their lengths; values that are not finite are skipped. A grid name that is not a valid attribute name is encoded the way GeoAttribCreate encodes invalid names (an `xn__` name), and a grid with no name writes `volume_min` and `volume_max`. Bool, mask, string and point grids have no range: the node warns when the group names one exactly, and notes it otherwise. A grid with no finite active value gets a note and no new attributes; where attributes of its name already exist, as from an earlier Min Max, its primitive is set to NaN in them. Other primitives without a range read 0 in attributes other grids wrote.
  Except for Min Max, scalar grids are float or double grids and vector grids are float or double vector grids. Other grids are left as they are: the node warns when the group names one exactly, and notes it in its info otherwise. Gradient by default.
- **Mask VDB** chooses the VDB of the Mask input by name pattern; the first that matches is used, and empty takes the first VDB. A mask on other voxels is resampled onto each grid's voxels. With the Mask input unconnected, whole grids are analysed. Empty by default.
- **Output Name** chooses how the results are named. Hidden for Min Max, which makes no grids:
  - **Keep Incoming Names** replaces each grid with its result, under the same name.
  - **Append Operation Name** adds each result beside its grid, named after it with the operation, such as `density_gradient`. The suffixes are `_gradient`, `_curvature`, `_laplacian`, `_cpt`, `_divergence`, `_curl`, `_magnitude` and `_normalize`.
  - **Custom** adds each result beside its grid, named **Custom Name**.
  Keep Incoming Names by default.
- **Custom Name** is the name of the results with Custom, and hidden for Min Max. Empty keeps the incoming names and replaces the grids. Empty by default.
