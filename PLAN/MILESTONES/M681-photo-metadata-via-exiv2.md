# M681 - Photo Metadata Via Exiv2

Member of F45 - Photo Library. The foundation for the photo catalog: link exiv2 and wrap it in one Engine class that reads EXIF/IPTC/XMP and embedded previews from any supported image or raw, and reads/writes XMP sidecars. Today nothing links exiv2 or any XMP library; raw EXIF comes from rawspeed's TIFF parser (`Engine/Nodes/IO/RawDecodeSupport.cpp` ~24, ~250), and exiv2 appears only in `tools/raw/darktable-ref.Dockerfile`. rawspeed is built from a pin in `tools/ci/local/fetch-assets.sh` (~239), the model for exiv2.

Sidecar naming follows darktable: `IMG_0001.CR3.xmp` beside the image (user: sidecar only, originals never modified).

## Scope

**In:**
- exiv2 built from a pin, with BMFF (CR3/HEIF) support, linked into Engine and bundled in the AppImage.
- `PhotoMetadata`: EXIF fields the catalog needs, keywords, title/caption, rating, flag, colour label, and the largest embedded preview.
- XMP sidecar read and write that preserves every property it doesn't own.

**Out:**
- Writing XMP into image files (user: sidecar only).
- Importing darktable or Lightroom develop settings (user, 2026-11-30: not planned).

**Edge cases:**
- A missing or unparseable sidecar reads as empty metadata, with a warning for the unparseable one; writing never discards an unparseable file silently (it is backed up as `.xmp.bak` first).
- Reject is `xmp:Rating = -1` (darktable and Lightroom both read it); pick has no standard property and is stored as `nucleon:Pick` in our own namespace.

**Assumptions:**
- exiv2 0.28.x builds with the devshell toolchain; it is GPLv2-or-later, compatible with the project's GPLv3-or-later.

## Phase 681.1: Dependency

- [x] M681.P1.T1 — Build exiv2 from a pin and link it
  - files: tools/ci/local/fetch-assets.sh, Engine/CMakeLists.txt, tools/ci/local/package.sh or tools/release/make-appimage.sh (whichever bundles libraries), CI cache keys if assets are cached per stamp
  - approach: Mirror rawspeed's pin-and-stamp block: fetch exiv2 0.28.x at a pinned tag, build with `EXIV2_ENABLE_BMFF=ON`, no XMP-toolkit-free mode, no tools/samples, into build/assets/exiv2; `find_package(exiv2)` against it in Engine. Bundle the shared library (or link statically like rawspeed) so the AppImage runs on a clean host.
  - verify: the devshell build links Engine with exiv2; `ldd` of the packaged AppImage binary resolves exiv2 from the bundle; a remote gate build passes.
  - size: M

## Phase 681.2: Metadata

- [x] M681.P2.T1 — Read EXIF, IPTC and XMP into PhotoMetadata
  - files: Engine/Photo/PhotoMetadata.h, Engine/Photo/PhotoMetadata.cpp (new), Engine/CMakeLists.txt, Tests/PhotoMetadata_Test.cpp (new)
  - approach: `PhotoMetadata::read(path)` returns a plain struct: capture time, make, model, lens, ISO, aperture, shutter, focal length, pixel size, orientation, GPS if present, keywords (`dc:subject`, `lr:hierarchicalSubject`), title, caption, rating, pick/reject, colour label — taken from the image's own metadata and then overridden by its sidecar if one exists. Exceptions from exiv2 become an error string on the result, never a throw.
  - verify: gtest on the existing raw/JPEG fixtures in Tests (no new camera raws; small synthetic JPEGs with written EXIF are fine): known fields read back; a nonexistent file yields an error result. (Bundled gtest is old: no GTEST_SKIP, no ASSERT_TRUE(ptr).)
  - size: M
- [x] M681.P2.T2 — Extract the embedded preview
  - files: Engine/Photo/PhotoMetadata.h, Engine/Photo/PhotoMetadata.cpp, Tests/PhotoMetadata_Test.cpp
  - approach: `PhotoMetadata::embeddedPreview(path, minLongEdge)` picks the smallest exiv2 preview at least `minLongEdge` long (else the largest), decodes it to a QImage and applies the EXIF orientation.
  - verify: gtest: a fixture with an embedded preview returns a non-empty, correctly oriented image; a file without one returns null.
  - size: M
- [x] M681.P2.T3 — Write the XMP sidecar, preserving what we don't own
  - files: Engine/Photo/PhotoMetadata.h, Engine/Photo/PhotoMetadata.cpp, Tests/PhotoMetadata_Test.cpp, Tests/fixtures/photo/darktable-sidecar.xmp (small text fixture)
  - approach: `PhotoMetadata::writeSidecar(imagePath, fields)` reads the existing sidecar (or starts empty), sets only rating, pick/reject, `xmp:Label` (Red/Yellow/Green/Blue/Purple) plus `darktable:colorlabels`, `dc:subject`, `lr:hierarchicalSubject`, `dc:title`, `dc:description`, and writes it back atomically (temp file + rename). Every other property, including darktable's history stack, stays as it was.
  - verify: gtest: writing a rating into a copy of the darktable fixture changes `xmp:Rating` and leaves `darktable:history` identical; read-after-write round-trips every owned field.
  - size: M

**Verification gate:** PhotoMetadata_Test passes in ctest; the packaged AppImage resolves exiv2 from its bundle; PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — exiv2 over a hand-written Qt XML reader (user): one library for EXIF, IPTC, XMP and embedded previews, matching darktable's field mapping.
- 2026-12-03 — exiv2 is linked statically (like rawspeed); nothing in the app references it yet, so the AppImage carries no exiv2 runtime dependency. Its CI asset cache is a separate `assets-exiv2-linux-` step: adding a path to the shared assets cache changes the cache version and cannot restore main's cache, whose ONNX Runtime copy is the only one left (upstream repo 404s). The shared cache gained `restore-keys: assets-linux-`.
- 2026-12-03 — Review round 1 (Codex, 7 findings, all fixed) in 96ec4088e4; gate green (run 47085477878). The fixes were large, so a second round runs.
