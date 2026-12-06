# VDBRename

Tolerance: none recorded.

VDBRename renames the VDB primitives on its Source input. The name is what a VDB is called downstream: VDBWrite stores it in the file, and it becomes the name of the field the VDB is on a USD volume, such as `field:emission`. Use it to give a grid read from a file the name a shader or a renderer looks for. The grids themselves are not touched, and neither is other geometry.

## Inputs

- **Source** is the geometry holding the VDBs to rename.

## Parameters

- **Group** chooses the VDB primitives to rename by name. It takes space-separated patterns, with `^` in front of one to leave out what it matches. `*` by default.
- **New Name** is the name the VDBs get. When Group matches several VDBs they all get it, and the USD conversion numbers the fields after the first. Empty leaves every name as it is, and the node warns. Empty by default.
