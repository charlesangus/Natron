# VDBWrite

Tolerance: none recorded.

VDBWrite writes the VDB primitives of its Source input to OpenVDB (.vdb) files, one file per frame. It writes when the node is rendered: from the Render button, the render queue or the command-line renderer. Evaluating the node, in the viewer or downstream, writes nothing. The input passes through unchanged, so the node can sit in the middle of a graph.

Each VDB primitive becomes one grid of the file, in primitive order. The grid is stored under the primitive's `name` attribute and keeps its class (fog volume, level set and so on), its transform and its metadata. Primitives that share a name are all written; OpenVDB files can hold several grids of one name, and readers that look a grid up by name take the first. Points, polygons and other primitives are not written.

Each file is written beside its final name and renamed over it once complete, so a cancelled render leaves every frame already written whole and never half a file.

## Inputs

- **Source** is the geometry holding the VDB primitives to write.

## Parameters

- **Filename** is the file to write. Write the frame number as `####` (one `#` per digit), `%04d`, `$F` (unpadded) or `$F4` (padded to 4 digits); a render over more than one frame needs one. Relative paths and project variables resolve as in other file parameters. Missing directories are created. Empty by default.
- **Group** chooses the VDB primitives to write: element numbers and ranges, group names or globs, `*` for everything, `@attribute` comparisons such as `@name==density`, and the prefixes `!` and `^`. Blank writes every VDB primitive. Empty by default.
- **Group Type** chooses whether the group selects **Points**, the VDB primitives on the selected points, or **Primitives**. **Guess from Group** takes the class a group name belongs to, and primitives for plain numbers. Guess from Group by default.
- **Save Float As Half** stores the values of float, double and vector grids as 16-bit half floats, for files about half the size at reduced precision. Off, each grid keeps the half-float flag it already has, such as one read from a file saved that way. Off by default.
- **Compression** chooses how voxel data is compressed. Every option leaves out inactive voxels that hold the background value.
  - **None** is the fastest to write and read, and the largest.
  - **Zip** gives small files every OpenVDB reader can open.
  - **Blosc** is faster than Zip at a similar size, but only readers built with Blosc can open its files.
  Zip by default.
- **Frame Range** chooses the frames a render writes: the **Input**'s frame range, the **Project**'s, or **Manual**, from **First Frame** to **Last Frame**. Project by default.

## Errors

Rendering fails, and the node shows why, when the input has no VDB primitive, when the group selects none, when the Filename is empty or has no frame number for a render over several frames, and when a file cannot be written; that message names the file.
