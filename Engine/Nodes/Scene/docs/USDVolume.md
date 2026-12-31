# USDVolume

Defines a `Volume` prim at Prim Path (default `/` and the node's name, such as
`/USDVolume1`, following renames until the path is edited) that reads an OpenVDB
(`.vdb`) file or frame sequence. The output is a scene: connect it to USDRender, a
USDMerge or a viewer.

## File and grids

File takes one file, or a sequence written with `####` (one `#` per digit) or
`%04d`, and resolves a relative path and path variables the way USDRead does, so a
saved project stays portable. Reload reads the files again, so a volume changed on
disk is what the node outputs, and lists their grids again.

The grids of the file are listed in Grids, one row per grid. For a sequence the
list is the union of the grids of its first and last files. Each row has:

- Grid: whether the volume binds the grid as a field. Every grid is bound by
  default. With all of them off the volume is authored with no fields and draws
  nothing, without an error.
- Field Name: the name the volume binds the grid under, as its `field:<name>`
  relationship and the name of the field prim. Renderers look fields up by it, so a
  file whose density grid is called something else needs it set to `density` for a
  volume shader that reads density. A name that is not a USD identifier is made one;
  the field's `fieldName` keeps the grid's real name. Empty, it is the grid's name.
  Two grids of one name in a file each get a row and are told apart by
  `fieldIndex`.

Changing the file, pressing Reload or a change to the file on disk lists the grids
again. A row whose grid is still in the file keeps its Grid and Field Name; the row
of a grid that is gone is hidden, keeping its values, and shows again when a file
with that grid is loaded. The rows, hidden ones too, are saved with the project, so
loading one does not read the files. A file that is missing, is not an OpenVDB file
or cannot be read sets a node error naming it and leaves the rows as they were.

Each field is an `OpenVDBAsset` carrying the file, the grid's `fieldName`,
`fieldDataType`, `fieldClass` (`levelSet` for a level set, `fogVolume` for a fog
volume, `staggered` for a staggered grid, otherwise `unknown`), for vector grids
`vectorDataRoleHint` and, where the file has two grids of one name, `fieldIndex`.
The volume's extent is the grids' bounding box, read from the file's metadata, so no
voxel data is loaded.

## Sequences

The sequence controls are those of the Read node: First Frame, Before First Frame,
Last Frame, After Last Frame, On Missing Frame, Frame Offset Mode, Start At and
Frame Offset, and they map frames onto files the same way. The file path and extent
are authored as time samples only where they vary; a single file authors them once.

- Hold, Loop and Bounce before the first and after the last frame map the frame
  onto the range as Read does.
- Black makes the volume invisible at those frames.
- On Missing Frame is Hold previous, Load next, Load nearest, Error or Black. Error
  sets a node error naming the missing file.
- The rows are the grids of the first and last files of the sequence. A grid missing
  from the file at a frame is a node warning naming the file and the grid; its field
  stays bound to that frame's file, and the renderer leaves it empty there.

There is no cap on the number of frames or the size of a file.

## Transform

The transform is translate, rotate in the chosen order (degrees) and scale (scale
x Uniform Scale) about Pivot, authored as one `xformOp:transform` matrix op on the
volume, as in USDXformPrim.

With the node selected in the node graph, the 3D view's Translate, Rotate, Scale and
Transform tools draw their handles on its prim, even when another prim is picked, and a
drag writes this node's transform knobs as one undoable edit, adding no node.

A Prim Path that is not an absolute prim path sets a node error and the scene
action fails. A prim name made from the Prim Path is sanitised where it is not a
valid identifier.

## Renderers

Every renderer reads the grids of a field's file itself; the node writes no voxel
data. A material with a volume shader (see USDAssignMaterial) chooses the fields a
volume renders by their Field Names.

- Storm draws the volume prim itself. Fields the volume's material does not read
  are ignored.
- Cycles reads the fields through NanoVDB and reads only OpenVDB assets. Fields are
  matched to the volume shader's attributes by Field Name. A volume with no
  material gets the default volume shader.
- MoonRay takes density, emission and velocity from one file, so every field of a
  volume must come from the same file; a volume whose fields span several files is
  not rendered, and a field named anything else is skipped. Name the grids
  `density`, `emission` and `velocity` with Field Name.

A renderer that cannot read a field raises a warning on the USDRender node naming
the volume and the field: a missing field prim, a missing file or grid, a file that
cannot be read, or an asset that is not OpenVDB.

Tolerance: none recorded.
