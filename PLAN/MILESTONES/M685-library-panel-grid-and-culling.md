# M685 - Library Panel Grid And Culling

Member of F45 - Photo Library. The dockable Library panel (user, 2026-11-30: a dockable panel, not a separate workspace): a virtualised thumbnail grid over the open catalog, a folder tree, take stacks, keyboard culling, catalog File menu actions and the import dialog. Thumbnails here are the embedded previews (M681 - Photo Metadata Via Exiv2); rendered thumbnails and the Viewer loupe are M686 - Library Thumbnails And Loupe.

Code: panels register through `Gui::registerTab` (`Gui/Gui.h` ~244, `Gui/RegisteredTabs.h` ~39); follow the Scene Graph panel (`Gui/SceneGraphPanel.h` ~80, created in `Gui/Gui05.cpp` ~126 via `GuiPrivate::createSceneGraphPanelGui`, `Gui/GuiPrivate.cpp` ~450). Async preview loading pattern: `Gui/LensBrowser.cpp` (`QFutureWatcher<QImage>` ~383, ~625). Catalog API: M682 - Photo Catalog Core.

## Scope

**In:**
- File > New Catalog, Open Catalog, recent catalogs, Import Photos (dialog: sources, recursion, in place / copy with date template), Rescan, Find Missing Folder, Save/Read Metadata to/from File.
- A grid with tiles showing thumbnail, rating, pick/reject, colour label, missing state, sidecar-newer badge and take count.
- Take stacks: one tile per image with a take-count badge; expanding the stack shows each take as a tile with its own rating and labels (user).
- Keyboard culling: 0-5 rating, P/X/U pick/reject/unflag, 6-9 colour labels (red, yellow, green, blue; purple from the menu), arrows and Home/End to move, Space to expand/collapse a stack. Applies to the selection.
- Folder tree sidebar.
- Fits a 1920x1080 screen at scale 1 docked beside the viewer.

**Out:**
- Filters and collections: M687 - Library Filters And Collections.
- Metadata editing beyond the culling keys: M688 - Keyword And Metadata Editor.

**Edge cases:**
- 100,000 images: the grid stays responsive (only visible tiles load).
- A missing image shows a greyed tile; culling still works on it.
- No catalog open: the panel shows New/Open buttons.

## Phase 685.1: Model and grid

- [x] M685.P1.T1 — Catalog grid model with lazy embedded thumbnails
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp (read API), Gui/PhotoLibraryModel.h, Gui/PhotoLibraryModel.cpp (new), Gui/CMakeLists.txt, a GuiTests gtest
  - approach: A `QAbstractListModel` over the catalog's current image list (one row per image, or per take when its stack is expanded) with roles for the tile fields. Thumbnails load on demand for visible rows on a worker pool: first from the catalog's `thumbnails` table, else `PhotoMetadata::embeddedPreview` at 512 px, stored back into the table. Subscribes to catalog change notifications and emits row changes.
  - verify: test: a catalog of 1,000 synthetic images populates in <1 s; requesting 50 visible thumbnails loads only those; a rating change emits one dataChanged.
  - size: L
- [x] M685.P1.T2 — The Library panel, its registration and the catalog File menu
  - files: Gui/PhotoLibraryPanel.h, Gui/PhotoLibraryPanel.cpp (new), Gui/PhotoLibraryTileDelegate.h/.cpp (new), Gui/Gui05.cpp, Gui/GuiPrivate.cpp, Gui/GuiPrivate.h, Gui/Gui.h, the File menu code, Gui/CMakeLists.txt
  - approach: A `QListView` in icon mode with a custom tile delegate drawing the tile fields, a folder tree sidebar (`QTreeView` over the catalog's folders, selecting one filters the grid to it and its subfolders), a thumbnail-size slider, registered as a tab like the Scene Graph panel. Add the File menu catalog actions and the Import Photos dialog wired to M682's API (import runs in the background with a progress bar in the panel). Recent catalogs stored in settings; the last one reopens at launch.
  - verify: GUI script under Xvfb: create a catalog, import a folder of 20 synthetic images, the grid shows 20 tiles; screenshot taken for the Feature UAT.
  - size: L

## Phase 685.2: Culling and stacks

- [x] M685.P2.T1 — Keyboard culling on the selection
  - files: Gui/PhotoLibraryPanel.cpp, Gui/PhotoLibraryTileDelegate.cpp
  - approach: Panel-scoped shortcuts (active only when the panel has focus, so the node graph's keys are unaffected) mapping the keys in Scope to M682's setters for every selected image or take, in one catalog transaction; the move keys advance the current tile after a rating when "auto-advance" is on (toggle in the panel, default off).
  - verify: GUI script: select three tiles, press 4 → all three rated 4 in the catalog; X → rejected; 7 → yellow.
  - size: M
- [x] M685.P2.T2 — Take stacks
  - files: Gui/PhotoLibraryModel.cpp, Gui/PhotoLibraryTileDelegate.cpp, Gui/PhotoLibraryPanel.cpp
  - approach: An image with takes shows a stack tile with a count badge; Space or clicking the badge expands it into the image's take tiles in place (each showing its own rating/labels and take name), and collapses back. Culling on a take tile edits the take's fields.
  - verify: GUI script: an image with takes main and bw expands to two take tiles; rating the bw tile changes only that take's row.
  - size: M

**Verification gate:** the model test and the panel GUI scripts pass under Xvfb (remote gate with `--gui`); grid scrolling over a 100,000-image synthetic catalog stays above 30 fps on the dev host (recorded); screenshots of the panel collected for the F45 - Photo Library UAT; PR CI green against the F45 branch.

## Decisions

- 2026-11-30 — Dockable panel, takes stacked under their image with their own ratings and labels (user).
- 2026-12-04 — M682's catalog has no read API (no listing, folder list or thumbnail read/store) and is a single exclusive connection used by one thread at a time. T1 adds the read API to `PhotoCatalog`: a bulk image list with takes and a folder filter, the folder list, and thumbnail read/store. All catalog calls stay on the GUI thread; workers only decode preview files.
- 2026-12-04 — Thumbnails fall back to a scaled decode of the image when it has no usable embedded preview (`PhotoMetadata::previewImage`), so plain JPEGs and PNGs get tiles; the thumbnail source key records which source was used.
- 2026-12-04 — Import and rescan reserve the catalog lease on the GUI thread before the worker is queued; GUI-thread catalog calls refuse quietly while a job holds it and the model retries after the job.
- 2026-12-04 — All tasks done at ff6c7abebf after two Codex rounds (9 findings: 7 fixed, 2 declined). Gate r2a green (run 47383682814): 1194/1194, photo_library_panel.py 46/46, photo_library_culling.py 40/40, photo_library_scroll_bench.py: 100,000 images imported in ~18 s, grid scroll 128-149 fps (worst frame 17-46 ms) on the CI runner, thumbnails requested only for visited rows (7,265 of 100,000).
- 2026-12-04 — Merged into feature/f45-photo-library as a41566e9a7 (PR #535, PR CI 47390625219 green).
