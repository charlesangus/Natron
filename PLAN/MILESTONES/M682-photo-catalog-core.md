# M682 - Photo Catalog Core

Member of F45 - Photo Library. The catalog is the source of truth (user, 2026-11-30): a SQLite file the user creates and opens (several catalogs allowed, Lightroom-style), referencing images where they are, with optional copy-on-import. XMP sidecars are written and read only on explicit actions. Engine-side only; the panel is M685 - Library Panel Grid And Culling.

Builds on `PhotoMetadata` (M681 - Photo Metadata Via Exiv2).

## Scope

**In:**
- Catalog file create/open/close with a schema version; images, folders, keywords, takes, collections and thumbnails tables.
- Import: add in place (recursive), or copy into a destination folder by a date template.
- Rescan: new files, missing files (flagged, never removed), sidecars newer than the catalog's last read (flagged), and Find Missing Folder.
- Explicit Save Metadata to File and Read Metadata from File for a set of images.
- A C++ API the panel and later members use.

**Out:**
- Any UI: M685 - Library Panel Grid And Culling.
- Python bindings for the catalog (not planned yet).
- Opening a catalog written by an older schema (no backward compatibility: refuse with a clear message).

**Edge cases:**
- The same file imported twice is one entry.
- A catalog opened while another process has it open: SQLite locking; the second open is refused with "catalog in use".
- Copy-on-import into a folder that already holds a same-named file: suffix `_1`, `_2`, …

**Assumptions:**
- SQLite 3 is available to link (EL9 `sqlite-devel` in the image, bundled in the AppImage); if not, P1.T1 vendors the amalgamation (public domain).

## Phase 682.1: Catalog file

- [x] M682.P1.T1 — Link SQLite and create the catalog schema
  - files: Engine/CMakeLists.txt, tools/ci/local/Dockerfile only if sqlite-devel is missing, Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp (new), Tests/PhotoCatalog_Test.cpp (new)
  - approach: `find_package(SQLite3)` (CMake's module); bundle libsqlite3 in the AppImage if it is not static. `PhotoCatalog::create(path)` / `open(path)` / `close()`, file extension `.ntcat`. Tables: `meta(schema_version)`, `folders(id, path)`, `images(id, folder_id, filename, file_size, mtime, capture_time, make, model, lens, iso, aperture, shutter, focal, width, height, orientation, rating, pick, label, title, caption, missing, sidecar_mtime_read, sidecar_newer)`, `keywords(id, parent_id, name)`, `image_keywords`, `takes(id, image_id, name, latest_version, rating, pick, label)`, `collections(id, parent_id, name, smart_query)`, `collection_images`, `thumbnails(image_id, take_id, long_edge, source_key, data)`. WAL mode, foreign keys on. A different `schema_version` is refused.
  - verify: gtest: create, close, reopen gives the schema; a catalog with a changed schema_version is refused with the message; a second concurrent open is refused.
  - size: M

## Phase 682.2: Import and rescan

- [x] M682.P2.T1 — Import in place or by copy
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp, Engine/Photo/PhotoImport.h, Engine/Photo/PhotoImport.cpp (new), Tests/PhotoCatalog_Test.cpp
  - approach: `PhotoImport` takes folders/files, recursion flag, mode (in place / copy to destination with a date template such as `{YYYY}/{YYYY}-{MM}-{DD}`), and runs on a worker with progress and cancel. Supported extensions: everything NativeRead accepts (raws via rawspeed, JPEG, TIFF, PNG, EXR, HEIF). Each image gets a row with PhotoMetadata's fields (sidecar included) in one transaction per 500 images.
  - verify: gtest on a temp folder of small synthetic images: in-place import adds every file once; re-import adds nothing; copy mode lands files under the dated folders with suffixes on clashes; cancel stops mid-way with a consistent catalog.
  - size: L
- [x] M682.P2.T2 — Rescan, missing images and Find Missing Folder
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp, Tests/PhotoCatalog_Test.cpp
  - approach: `rescan(folders)` adds new files, sets `missing` on files that are gone (never deletes rows), clears it on files that came back, and sets `sidecar_newer` when a sidecar's mtime is later than `sidecar_mtime_read`. `relocateFolder(oldPath, newPath)` re-points a folder and its subfolders when the new location holds the same filenames, and clears `missing`.
  - verify: gtest: delete a file → missing; restore → cleared; touch a sidecar → sidecar_newer; move the folder and relocate → all images found.
  - size: M

## Phase 682.3: Metadata

- [x] M682.P3.T1 — Edit metadata and the explicit sidecar actions
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp, Tests/PhotoCatalog_Test.cpp
  - approach: Setters for rating, pick/reject, label, title, caption and keywords (by hierarchical path, creating keyword rows), on images and on takes, each a transaction with change notification (a callback list the GUI model can subscribe to). `saveMetadataToFile(ids)` writes each image's sidecar through `PhotoMetadata::writeSidecar` (and a take's own sidecar `IMG_0001.CR3.<take>.xmp` for named takes) and updates `sidecar_mtime_read`; `readMetadataFromFile(ids)` overwrites the catalog fields from the sidecar and clears `sidecar_newer`. Nothing writes sidecars implicitly.
  - verify: gtest: set fields → no sidecar on disk; save → sidecar holds them; edit the sidecar externally, rescan, read → catalog takes the file's values.
  - size: M

**Verification gate:** PhotoCatalog_Test passes in ctest, including an import of 10,000 tiny synthetic images in under 60 s in the release build; PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — Catalog first, user-chosen catalog files, add in place with optional copy (user).
- 2026-11-30 — Sidecars are written and read only on explicit actions (user); missing images are flagged and relocated, never auto-removed (user).
- 2026-12-03 — Copy-mode import skips suspected duplicates: an image already in the catalog with the same original filename, file size and capture time (user). Same-named but different files still get `_1`, `_2`.
- 2026-12-03 — Gate green (run 47137762035): 10,000-image import in 3.4 s. A reject is stored as `xmp:Rating = -1` and clears the star rating, as darktable does. When exiv2 cannot open an image, its sidecar is still read and stored.
