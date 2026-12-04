# M684 - Versioned Photo Takes

Member of F45 - Photo Library. Each image's edit is a sidecar project beside it, versioned, with optional named takes (user, 2026-11-30): `IMG_0001.CR3.v001.ntpz`, and for a take named `bw`, `IMG_0001.CR3.bw.v003.ntpz`. Save overwrites the current version; **Version Up** writes the next number; **Save As Take** starts a named take at v001. A new take is made from a user-set default template graph. Opening a take makes it the current project.

Code: project save/load `Engine/Project.h` (`loadProject` ~134, `saveProject` ~201, `.ntpz` bundles via `classifyOpenTarget` ~112); `AppInstance` save/load (`Engine/AppInstance.h` ~617-620); template import `Engine/ProjectTemplateImport.cpp`. Catalog: M682 - Photo Catalog Core (`takes` table); output node: M683 - Render Output Node.

## Scope

**In:**
- Take/version naming: parse and format.
- Create a take from the default template, re-pointing its Read at the image.
- Open a take's latest version as the current project; Save, Version Up and Save As Take; catalog `takes` rows kept in step.
- Rescan discovers take files on disk.

**Out:**
- The panel's tiles and stacks: M685 - Library Panel Grid And Culling.

**Edge cases:**
- Take names are `[A-Za-z0-9_-]+` and may not look like a version (`v` followed by digits).
- An image whose filename has extra dots (`a.b.CR3`) parses correctly, since the image name is matched first.
- A take file edited or added outside the app is picked up by the next rescan; a deleted latest version falls back to the highest remaining one.
- Version Up when the next number already exists on disk skips to the first free number.

**Assumptions:**
- The default template is a saved project/template the user picks in Preferences; with none set, the built-in default is Read → RenderOutput (purpose empty) → Viewer.

## Phase 684.1: Naming and creation

- [x] M684.P1.T1 — Parse and format take file names
  - files: Engine/Photo/PhotoTakes.h, Engine/Photo/PhotoTakes.cpp (new), Engine/CMakeLists.txt, Tests/PhotoTakes_Test.cpp (new)
  - approach: `TakeName { imagePath; take (empty = main); version }` with `format()` and `parse(path, knownImageNames)`, plus `listTakes(imagePath)` globbing `<image>.*v[0-9]*.ntpz` and grouping into takes with their versions.
  - verify: gtest: round-trips for main and named takes, three-digit and longer versions, dotted image names; invalid take names rejected; listTakes groups a folder of mixed files correctly.
  - size: M
- [x] M684.P1.T2 — Create a take from the default template
  - files: Engine/Photo/PhotoTakes.h, Engine/Photo/PhotoTakes.cpp, Engine/Settings.h, Engine/Settings.cpp (preference `photoDefaultTemplate`), Tests/PhotoTakes_Test.cpp
  - approach: `createTake(image, takeName)` loads the template (or builds the built-in default), points its Read nodes whose file is the template's placeholder (or its single Read) at the image, saves `<image>.[take.]v001.ntpz`, and adds the `takes` row.
  - verify: gtest: with no template set, the new take file loads with a Read on the image and a RenderOutput; with a template set, its nodes are present and its Read re-pointed.
  - size: M

## Phase 684.2: Open and version

- [x] M684.P2.T1 — Open a take as the project; Save, Version Up and Save As Take
  - files: Engine/Photo/PhotoTakes.cpp, Engine/AppInstance.h, Engine/AppInstance.cpp, Gui/Gui.cpp or the File menu code, Gui/GuiAppInstance.cpp, Tests/PhotoTakes_Test.cpp
  - approach: `openTake(image, take)` opens the latest version through the existing close-and-load path (so the save prompt for a modified project is the normal one). While the open project is a take, the File menu shows Version Up and Save As Take; Save writes the current version. Each save updates the catalog's `takes.latest_version` and invalidates that take's thumbnail key (consumed by M686). The window title shows image, take and version.
  - verify: gtest at Engine level: open → version up → file v002 exists and is current; save as take `bw` → `bw.v001`; catalog rows match. A GUI script under Xvfb exercises the menu actions.
  - size: L
- [x] M684.P2.T2 — Rescan discovers takes on disk
  - files: Engine/Photo/PhotoCatalog.cpp, Engine/Photo/PhotoTakes.cpp, Tests/PhotoCatalog_Test.cpp
  - approach: Extend M682's `rescan` to run `listTakes` per image and add, update or remove `takes` rows from what is on disk (a take whose files are all gone is removed; its rating stays in the catalog only while it exists).
  - verify: gtest: create v001 and v002 outside the catalog → rescan shows latest v002; delete v002 → latest v001; delete all → the take row is gone.
  - size: M

**Verification gate:** PhotoTakes_Test and PhotoCatalog_Test pass in ctest; the take-menu GUI script passes under Xvfb; PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — Separate versioned sidecar projects with optional take names, explicit Version Up (user).
- 2026-12-03 — The main take gets a `takes` row with an empty name, so its latest version and thumbnail key are tracked like a named take's.
- 2026-12-04 — Background app instances after the first get their own `appN` Python namespace (the scratch instance that builds a take from a template clashed with the open project's node names). Gate green (run 47276187896), take-menu GUI script 20/20; File menu screenshot sent to the user.
- 2026-12-04 — Done: PR #528 merged into feature/f45-photo-library (13b4029fd7) after two Codex rounds (9 findings fixed); gate r2a green (1192/1192, photo_take_menu.py 20/20).
