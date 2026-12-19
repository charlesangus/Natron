# PyroPostProcess

Tolerance: none recorded.

PyroPostProcess prepares a pyro simulation's volumes for output: it can add wind to the velocity, combine volumes, cull voxels, resample, fold the flame into the density and store the volumes as 16-bit floats. Each step is switched on separately and does nothing while off. The steps run in this order: combine same-named volumes, merge vector components, add wind, fold the flame into the density, cull, resample, convert to half precision, compute min and max. PyroSolver's Output Post-Process group holds the same controls, except that its wind is the solver's own Wind Speed and Wind Direction.

## Input

- **Source** holds the VDB primitives to process, usually PyroSolver's or PyroBakeVolume's output. Anything that is not a volume passes through.

## Parameters

- **Vector VDBs** is a list of names, separated by spaces and with wildcards, of vector volumes. The float volumes named `<name>.x`, `<name>.y` and `<name>.z` are merged into one vector volume of that name. `vel` by default.
- **Combine Volumes** combines volumes that share a name into one, taking the larger value where they overlap. Off by default.
- **Add Wind To Velocity Field** adds the wind to the velocity volume's active voxels. Off by default.
- **Velocity Volume** is the vector volume the wind is added to. `vel` by default.
- **Wind Direction** is the direction the wind blows in. Its length does not matter. 1, 0, 0 by default.
- **Wind Speed** is the wind's speed, in world units per second. 1 by default.
- **Flame Density** raises the density volume to the flame volume times this wherever that is larger, so flame without smoke still has the density a renderer needs to draw it. 0 leaves the density as it is.
- **Density Volume** is the density volume Flame Density raises. `density` by default.
- **Flame Volume** is the flame volume Flame Density reads. `flame` by default.
- **Cull Volume** deactivates voxels, so the volumes keep fewer of them. With a Cull Mask Volume it keeps the voxels the mask is active at and at or above Cull Threshold; without one each volume drops its voxels whose value, or vector length, is below Cull Threshold. Off by default.
- **Cull Mask Volume** is the float volume whose active region is kept. Empty, or a name that is no volume, culls each volume by its own values. `density` by default.
- **Cull Threshold** culls voxels below this value. 0.001 by default.
- **Resample Volumes** is a list of names, separated by spaces and with wildcards, of the volumes Voxel Size Scale resamples. A component volume such as `vel.x` matches as `vel` too. `*` by default.
- **Voxel Size Scale** scales the voxel size of the Resample Volumes: 2 doubles it, which halves the voxels along each axis. 1 does nothing.
- **Use 16bit Float** rounds the float and vector volumes' values to half precision and marks them to be saved as half floats, which halves the size of a saved file. A reader that wants 32-bit floats still reads them. Off by default.
- **Compute Min/Max Values** stores each float or vector volume's smallest and largest value, or a vector's shortest and longest, in its metadata as `pyroMin` and `pyroMax`. Off by default.

Max Vis Resolution is not here: PyroBakeVolume and PyroSolver add the proxy-purpose preview volume after the post-process, so it is made from the processed volumes.
