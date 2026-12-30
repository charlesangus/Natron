# M1030 - Embed Profiles In Photo Exports

Exported photos carry the ICC profile of the colours they hold, and their print resolution. Today the Write sets only `oiio:ColorSpace`, which never embeds a profile, so a lab reads an Adobe RGB JPEG as sRGB, off by 2.4 to 2.7 dE00 on average. M1028 - ICC Engine supplies the profiles.

Code: read from `feature/f45-photo-library`, which must land first. `NativeWrite::outputProcessor` (~1801 there) picks the conversion and the tag; the spec is filled from ~2580 in `Engine/Nodes/IO/NativeWrite.cpp`. The display-and-view output that photo exports use exists only on that branch.

**Facts an implementer needs** (OpenImageIO 3.1.20 and 3.2.3 tested; the image has 3.1.16):
- `oiio:ColorSpace` alone embeds nothing in JPEG, TIFF or PNG.
- PNG with both a profile and an sRGB tag gets `iCCP` and `sRGB` chunks, which conflict. Clear the tag when embedding.
- **JPEG profiles over about 64 KB are written corrupt:** the last segment is wrong, because `jpegoutput.cpp` computes each segment's offset from the last one's shorter length. One segment holds at most 65519 bytes of profile. TIFF and PNG return every byte.
- Resolution survives in all three formats (`XResolution`, `YResolution`, `ResolutionUnit`).

## Scope

**In:**
- The Write embeds a matching built-in profile in display-referred JPEG, PNG and TIFF, and writes pixels per inch when set.
- Photo exports use both.

**Out:**
- Converting to another profile, lab or paper profiles, and large JPEG profiles: M1032 - Recipe Driven Exports.
- EXR, DPX and other scene-referred files: no ICC.
- Other display-referred formats (WebP, HEIC, AVIF): they keep the tag only.

**Edge cases:**
- **Colours that match no built-in profile** (for example a gamma 2.4 display): no profile is written, and the Write and the export summary say so.
- **Source photo metadata:** an ICC profile or Exif colour space copied from the source never overrides the new one.
- **Multi-part or multi-view files:** each part with a colour plane gets the profile.
- **Data layers or a raw colourspace:** no profile.
- **A profile over 65519 bytes in a JPEG:** refused with a message, until M1032 - Recipe Driven Exports removes the limit.

**Assumptions:**
- The Exif `ColorSpace` tag must be sRGB for sRGB files and "uncalibrated" otherwise; check what OpenImageIO writes on its own.

## Phase 1030.1: Write

- [x] M1030.P1.T1 — Match an OCIO colourspace to a built-in profile
  - files: new Engine/Icc/IccColourSpaceMatch.{h,cpp}, Tests/IccColourSpaceMatch_Test.cpp
  - approach: Convert a small fixed set of encoded values from the colourspace to CIE XYZ D65 with the project's config, and compare with each built-in `IccProfile` (sRGB, Adobe RGB compatible, Display P3). Match by result, never by name, so custom configs work. Cache per config and colourspace. Return none for data spaces and configs with no path to CIE XYZ.
  - verify: ctest: the built-in Studio config's sRGB, Display P3 and Adobe RGB encodings match their profiles; ACEScg, a gamma 2.4 display and a raw space match none; a custom config with a renamed sRGB space still matches.
  - size: M

- [x] M1030.P1.T2 — Embed the profile and resolution in NativeWrite
  - files: Engine/Nodes/IO/NativeWrite.{h,cpp}, Engine/Nodes/IO/OiioWriteSupport.{h,cpp} (`applyMetadata`, `paramVisibility`), Engine/Nodes/IO/docs/NativeWrite.md, the NativeWrite test suite
  - approach:
    - Knobs: `embedProfile` ("Embed Profile", on) and `pixelsPerInch` ("Pixels Per Inch", 0 writes none), shown only for JPEG, PNG and TIFF.
    - Apply them after `applyMetadata`, so source metadata cannot win: set `ICCProfile` as a UINT8 array, erase `oiio:ColorSpace` when embedding, and set the Exif colour space to agree.
    - Refuse a JPEG profile over 65519 bytes with a message on the node.
    - A missing match sets a warning on the node, not an error.
  - verify: ctest: JPEG, PNG and TIFF at 8 and 16 bits read back with the exact profile bytes and 300 ppi; the PNG has `iCCP` and no `sRGB` chunk (parse the file); an input with its own ICC and Exif colour space does not leak them; EXR has none; an oversized synthetic profile is refused for JPEG and exact in TIFF.
  - size: M

## Phase 1030.2: Photo export

- [x] M1030.P2.T1 — Use them in photo exports
  - files: Engine/Photo/RenderOutputAttach.{h,cpp}, Engine/Photo/PhotoExport.{h,cpp}, Engine/Nodes/IO/docs/RenderOutput.md, Tests/PhotoExport_Test.cpp, Tests/gui/photo_library_export.py
  - approach: The attached Write keeps Embed Profile on. Add `pixelsPerInch` to `RenderOutputOverrides`, 300 by default for display-referred files. Report a file written without a profile as a warning on its item, beside the existing errors, without failing it.
  - verify: ctest PhotoExport_Test: the built-in Web preset gives a JPEG with the sRGB profile and 300 ppi; an export through a display that matches nothing finishes with one warning naming the display. The GUI export script passes.
  - size: M

**Verification gate:** full ctest green, including the NativeWrite and PhotoExport suites; remote GUI gate with `--gui Tests/gui/photo_library_export.py`. UAT is collected at F64 - Display Rendering And Print.

## Decisions

- 2026-12-23 — Needs M1028 - ICC Engine for the built-in profiles and hashing, which the report's table did not list; a second copy of either would have to be removed later (planner).
- 2026-12-24 — **Ships with F64 - Display Rendering And Print (user):** not split out to main ahead of the Feature.
- 2026-12-29 — All tasks implemented in a958927ffc (milestone/m1030-embed-profiles-in-photo-exports). `pixelsPerInch` 0 means the Write states no resolution of its own; a resolution in the source metadata passes through. The oversized-JPEG-profile refusal is tested on the helper, not a full render.

- 2026-12-30 — Merged into feature/f64-display-rendering-and-print via PR #886 (beb91c34c4) after gate f64-g3 green (ctest 1876/1876, photo_library_export 48/0, output_recipes 52/0). Screenshots go to the F64 UAT.
