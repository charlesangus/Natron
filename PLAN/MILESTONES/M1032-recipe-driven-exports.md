# M1032 - Recipe Driven Exports

Each Render Output node names an output recipe, and the export writes through it: converted to the recipe's file profile, at its print size, with the profile embedded. One export can then write web, lustre and matte files together. M1031 - Output Recipes supplies the recipes and M1028 - ICC Engine the conversion.

Code: read from `feature/f45-photo-library`, which must land first: `Engine/Nodes/IO/RenderOutput.*`, `Engine/Photo/RenderOutputAttach.*`, `Engine/Photo/PhotoExport.*`, `Gui/PhotoExportDialog.*`, `Engine/Nodes/IO/NativeWrite.*`.

**What changes.** Today a preset mixes what the file is (type, size, colourspace, depth, quality) with where it goes (purposes, folder, name, conflicts), and a preset value beats the node's own. Now the recipe takes the first group, the preset keeps the second, and the output's recipe wins unless the preset overrides it (user, 2026-12-23). Old presets and the replaced node knobs are dropped, not converted.

**Facts an implementer needs:**
- The proof is only honest if the file is made from the same picture through the same transform. Use `IccTransform::toFile`, never the preview cube.
- lcms2 takes about 1.1 s per megapixel on one N100 core, so convert rows in parallel.
- 8 bits is enough for sRGB and Adobe RGB files (mean rounding error 0.20-0.26 dE00). Files in a paper profile should be 16-bit.
- OpenImageIO 3.1.16-3.2.3 corrupts JPEG profiles over about 64 KB, and lab profiles are far larger (see M1030 - Embed Profiles In Photo Exports).
- Library exports now use the active viewer's display and view. `takeDisplayTransform` in `Engine/Photo/PhotoThumbnailWorker.cpp` (~150) already resolves the Take's own, for thumbnails.

## Scope

**In:**
- File-profile conversion in the Write, and large JPEG profiles.
- The recipe field on Render Output, and recipe precedence in exports.
- The split of export presets, the output checklist, and the Take's own view.

**Out:**
- Proofing in the viewer, and the pre-export checks about proof profiles, embedding, ppi and shape: M1026 - Print Preview And Soft Proof.
- Applying a viewer process in exports: M1027 - Exports Apply Viewer Process.
- Output sharpening: M1033 - Output Sharpening And Final Size Preview.
- CMYK files, printing, and importing old presets.

**Edge cases:**
- **Render Output without a recipe:** takes the preset's recipe.
- **Recipe changed in the store after use:** the node exports with its own saved copy, says the stored one differs, and offers Update Recipe or Keep Recipe.
- **Recipe missing from the store (another machine, deleted):** the saved copy still works.
- **File profile missing or changed:** that output fails with an error naming the profile. Other outputs continue. Never sRGB instead.
- **Two outputs with the same file name:** the existing suffix rule applies.
- **Print size against the picture's orientation:** the size has no orientation; the picture fits inside it, keeping its shape.
- **Scene-referred recipe types (EXR):** no ICC conversion; they follow the preset's existing scene-referred option.
- **Cancel during conversion:** stops within a few rows and leaves no partial file.

**Assumptions:**
- The background render process can read the store's profile files. It receives a path and a hash and checks the hash.

## Phase 1032.1: Writing

- [ ] M1032.P1.T1 — Convert to a file profile in NativeWrite
  - files: Engine/Nodes/IO/NativeWrite.{h,cpp}, Engine/Nodes/IO/OiioWriteSupport.{h,cpp} (row conversion), Engine/Nodes/IO/docs/NativeWrite.md, the NativeWrite test suite
  - approach:
    - Knobs, shown for display-referred files: `fileProfile` ("File Profile": Picture's Own, the built-ins, Custom), `fileProfileFile` ("File Profile File"), `fileIntent` ("File Intent"), `fileBlackPointCompensation` ("File Black Point Compensation"), and a hidden `fileProfileHash`.
    - Run `IccTransform::toFile` after the OCIO conversion and before quantising, in float, over row bands in parallel with one shared transform. Check for cancellation per band.
    - Its input is the picture's encoding by the same rule as the proof cubes: the matching built-in profile, else Rec.2020 gamma 2.4 through OCIO.
    - Embed the profile converted to. A hash mismatch or missing file fails the write with a message.
  - verify: ctest: a P3 picture to sRGB, Adobe RGB and the synthetic printer profile matches direct lcms2 within rounding at 8 and 16 bits; Picture's Own is bit-identical to before; a missing or altered profile fails and writes no file; cancel leaves no file.
  - size: L

- [ ] M1032.P1.T2 — Write large profiles into JPEG files
  - files: new Engine/Nodes/IO/JpegIccSegments.{h,cpp}, Engine/Nodes/IO/OiioWriteSupport.cpp (before the temporary file is renamed), the NativeWrite test suite
  - approach: For a JPEG profile over 65519 bytes, let OpenImageIO write the file without one. Then rewrite the temporary file with correct `APP2` `ICC_PROFILE` segments, numbered from 1, after the leading `APP0`/`APP1` segments, and copy the rest unchanged. Refuse a profile needing more than 255 segments. Remove the refusal M1030 - Embed Profiles In Photo Exports added. File the bug with OpenImageIO, without naming this project's users or files.
  - verify: ctest: synthetic profiles of 60 KB, 65519 bytes, 65520 bytes and 1 MB come back byte for byte through an independent segment parser and OpenImageIO's reader; the pixels and Exif are unchanged.
  - size: M

## Phase 1032.2: Recipes in the graph

- [ ] M1032.P2.T1 — Recipe field on Render Output
  - files: Engine/Nodes/IO/RenderOutput.{h,cpp}, Engine/Nodes/IO/docs/RenderOutput.md, Tests/RenderOutput_Test.cpp
  - approach:
    - Add `recipe` ("Recipe": None plus the store's recipes, exact-ID match, a missing one kept), a hidden `recipeCopy` holding the JSON as used, `overrideSize` ("Override Size") with `printSize` ("Print Size", width and height), `printUnits` ("Print Units", inches or centimetres) and `pixelsPerInch` ("Pixels Per Inch").
    - Remove `useOutputSettings`, `fileType`, `resize`, `resizeValue`, `outputColourspace`, `bitDepth` and `quality`. Keep `purpose` and `fileNameTemplate`.
    - Choosing a recipe saves its copy. When the stored revision or content differs, show a message on the node with `updateRecipe` ("Update Recipe") and `keepRecipe` ("Keep Recipe") enabled.
    - The node label shows the purpose and the recipe.
  - verify: ctest RenderOutput_Test: pixels still pass through; saving and loading a project keeps the copy; editing the stored recipe leaves the copy and enables the buttons; Update replaces it; a recipe absent from the store still resolves.
  - size: L

- [ ] M1032.P2.T2 — Exports follow each output's recipe
  - files: Engine/Photo/RenderOutputAttach.{h,cpp}, Tests/RenderOutput_Test.cpp
  - approach:
    - Replace `mergeSettings` with one resolved recipe per output: the preset's when it applies to every output, else the output's own, else the preset's, else Full Size Master.
    - Attach a Reformat from `OutputRecipe::resolveSize` and a Write set from the recipe, with file profile, embedding, ppi, bit depth and quality.
    - `planOutputFiles` uses the same resolution, so the dialog's count and names stay right. Return warnings beside errors.
  - verify: ctest RenderOutput_Test: a graph with web, lustre and matte outputs writes three files with their own sizes, profiles and depths in one run; the "every output" override gives all three one recipe; a missing file profile fails one output only.
  - size: L

- [ ] M1032.P2.T3 — Split presets and use the Take's own view
  - files: Engine/Photo/PhotoExport.{h,cpp}, Engine/Photo/PhotoThumbnailWorker.cpp (move `takeDisplayTransform` to a shared place such as Engine/Photo/PhotoTakes), Tests/PhotoExport_Test.cpp
  - approach:
    - `PhotoExportPreset` keeps name, purposes, folder and file name templates, conflict policy and the scene-referred option. It gains `outputs` (names to include; empty means all), `recipe`, `recipeFor` (outputs without a recipe, or every output) and `pictureView` (the Take's own by default, or the active viewer).
    - Built-in presets: Web and Full Size Master, each supplying its recipe to outputs without one.
    - Bump the file's format version. An older file is reported and left alone, not converted.
    - The Take's own view comes from its first viewer, as thumbnails do; a Take without a viewer uses the project default.
  - verify: ctest PhotoExport_Test: a Take whose saved view differs from the active viewer exports with its own by default and with the viewer's when asked; the output checklist filters by name; an old preset file yields the built-ins plus one message and stays on disk.
  - size: L

## Phase 1032.3: Export dialog and docs

- [ ] M1032.P3.T1 — Export dialog for recipes and outputs
  - files: Gui/PhotoExportDialog.{h,cpp}, Tests/gui/photo_library_export.py
  - approach:
    - Replace the file fields with a Recipe menu and its "outputs without a recipe / every output" choice, a checklist of output names found in the selection, and the Picture View choice.
    - The summary lists each file with its recipe, pixels, ppi and profile, then the warnings and errors. Replan on the worker thread, as now.
    - Add an "Edit Recipes..." button. Fits 1920x1080 at scale 1.
  - verify: Tests/gui/photo_library_export.py: exports a Take with two outputs and different recipes, checks both files' size and embedded profile, unticks one output and gets one file, and overrides both with Web.
  - size: L

- [ ] M1032.P3.T2 — Docs
  - files: docs/user/content/output-recipes.md, new docs/user/content/photo-export.md, Engine/Nodes/IO/docs/RenderOutput.md, docs/design/icc-engine.md
  - approach: Explain precedence, several outputs in one Take, the saved copy with Update and Keep, print sizes, and the Take's own view. Name no other application and no lab.
  - verify: the pages match the labels; the doc checkers pass.
  - size: M

**Verification gate:** full ctest green, including RenderOutput_Test, PhotoExport_Test and the NativeWrite suite; remote GUI gate with `--gui "Tests/gui/photo_library_export.py Tests/gui/photo_take_menu.py Tests/gui/output_recipes.py"`. Screenshots and UAT are collected at F64 - Display Rendering And Print.

## Decisions

- 2026-12-23 — The output's recipe beats the preset, with an explicit override; library exports use the Take's own saved view, with the active viewer as an option (user; `DECISIONS/2026-12-23-photo-print-colour-management-report.md`).
- 2026-12-23 — File conversion and large JPEG profiles moved here from M1026 - Print Preview And Soft Proof: a recipe with a file profile that nothing converts to would write wrongly labelled files (planner).
- 2026-12-23 — A preset's recipe also fills outputs that have none, because a new Take's Render Output starts without one and must still export (planner).
