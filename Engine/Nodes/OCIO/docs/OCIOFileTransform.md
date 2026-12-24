# OCIOFileTransform

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| OCIOFileTransform | transcendental | `expectRender()`'s default, 1e-5 | against OpenColorIO's `FileTransform` |

`OCIOFileTransform` (`OCIOFileTransform.h`, plug-in ID `OCIOFileTransform`) applies a transform
OpenColorIO reads from `file` (a LUT, a matrix, a CDL, a CLF...) to RGB, `direction` forward or
inverse, with `interpolation` (nearest, linear, tetrahedral or best) and the context variables of the `ocioContext` group (`contextKey1`..`contextKey4` with
`contextValue1`..`contextValue4`), which a `$VARIABLE` in the file name reads too. Alpha is left as it is. No file is an identity.

- **CCC id.** For a `.ccc` or `.cdl`, `CCCId` picks the correction; `CCCIdMenu` lists the
  file's ids.
- **Reload.** `reload` reads the file again through the project's colour management, so a file
  changed on disk is what the node applies.
- **ICC profiles.** A `.icc`, `.icm` or `.pf` file is read only when it is a matrix profile: three
  colorant tags and tone curves, as monitor and working-space profiles usually are. A profile with
  lookup tables, whether alone or beside a matrix, is an error that names the kind, and the input
  passes through; the node never applies just the matrix of such a profile. Reload reads the file
  again, so a replaced profile is checked again.
- **Errors.** A file that cannot be read is a persistent error, and the input passes through.
- **GPU.** None yet: the node renders on the CPU.

The tolerance is the `expectRender()` default in `Tests/Native/OcioNodeTestSupport.h`
(`Tests/Native/NativeOCIOFileTransforms_Test.cpp`).
