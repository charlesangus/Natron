# M688 - Keyword And Metadata Editor

Member of F45 - Photo Library. A metadata side panel for the selection: read-only EXIF, editable title and caption, a hierarchical keyword tree, and copy/paste/sync of metadata across a selection (user, 2026-11-30). Edits go to the catalog only; sidecars are written by the explicit Save Metadata to File action (M682 - Photo Catalog Core).

## Scope

**In:**
- Metadata pane in the Library panel: EXIF summary (camera, lens, exposure, date, size), title, caption, rating, pick, label, keywords of the selection, with mixed values shown as such.
- Keyword tree: create, rename, reparent (drag), delete; tick to apply/remove on the selection; type-ahead entry that creates `parent|child` paths.
- Copy Metadata / Paste Metadata / Sync Metadata with a field picker.

**Out:**
- Editing EXIF fields.

**Edge cases:**
- Renaming a keyword renames it on every image; deleting one used by images asks first.
- Paste onto takes applies to the take rows, onto images to the image rows.

## Phase 688.1: Editor

- [x] M688.P1.T1 — Keyword tree operations in the catalog
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp, Tests/PhotoCatalog_Test.cpp
  - approach: Rename, reparent, merge and delete for keyword rows; apply/remove a keyword on a set of images or takes in one transaction; counts per keyword for the tree.
  - verify: gtest: reparent moves the subtree; rename shows on all images; merge unites two keywords' images.
  - size: M
- [x] M688.P1.T2 — The metadata pane and keyword tree UI
  - files: Gui/PhotoMetadataPane.h, Gui/PhotoMetadataPane.cpp, Gui/PhotoKeywordTree.h, Gui/PhotoKeywordTree.cpp (new), Gui/PhotoLibraryPanel.cpp, Gui/CMakeLists.txt
  - approach: A pane docked inside the Library panel showing the Scope fields for the selection (mixed values as "<mixed>"), editing through M682's setters; the keyword tree with check states (checked / partial / unchecked over the selection) and drag reparenting; type-ahead entry with `|` hierarchy.
  - verify: GUI script under Xvfb: select two images, type keyword `Places|Paris` → both carry it and the tree shows Places > Paris ticked; edit caption with both selected → both updated.
  - size: L
- [x] M688.P1.T3 — Copy, paste and sync metadata
  - files: Gui/PhotoLibraryPanel.cpp, Gui/PhotoMetadataSyncDialog.h, Gui/PhotoMetadataSyncDialog.cpp (new), Engine/Photo/PhotoCatalog.cpp
  - approach: Copy Metadata stores the current tile's fields; Paste applies them to the selection with a field picker (rating, pick, label, title, caption, keywords); Sync applies the current tile's chosen fields to the rest of the selection. One catalog transaction each.
  - verify: GUI script: copy from one tile, paste keywords only onto three → they gain the keywords, ratings unchanged.
  - size: M

**Verification gate:** PhotoCatalog_Test passes in ctest; the metadata GUI scripts pass under Xvfb (remote gate with `--gui`); screenshots collected for the F45 - Photo Library UAT; PR CI green against the F45 branch.

## Decisions

- 2026-12-05 — **Paste/Sync keywords replace the target's keyword set** (implementer, needs F45 UAT confirmation); the dialog says so. Keyword rename/move/merge also rewrite smart-collection filter paths so those collections keep matching. Code: 2cdbfc91a0 on milestone/m688-keyword-and-metadata-editor.
- 2026-12-05 — Gate g2 (1af63e2528): PhotoKeywordTreeTest/PhotoCatalogTest and the metadata, filters and panel GUI scripts pass. The two ctest failures, NatronUtilityCancelTest GpuTiles convergence and a USDRenderMoonRayTest timeout, are outside this milestone's code and were accepted. Draft PR #565 against feature/f45-photo-library; Claude review round 1 (Codex quota exhausted).
- 2026-12-05 — Review closed after 2 rounds (r1: 9 fixed; r2: 3 fixed — pane writes queue via runQueuedWrite instead of failing on the catalog lease). Gate g5 fully green on f216dcc1ac (1271/1271, PhotoCollectionTest 20/20, five photo-library GUI scripts). PR #565 ready; screenshots sent for user OK.
- 2026-12-05 — User approved the screenshots; merge on green PR CI.
