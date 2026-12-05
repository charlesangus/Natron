# M687 - Library Filters And Collections

Member of F45 - Photo Library. Find images across the catalog: a filter bar, manual collections and saved smart collections in the Library panel's sidebar (user, 2026-11-30). Builds on M682 - Photo Catalog Core's `collections` tables and M685 - Library Panel Grid And Culling.

## Scope

**In:**
- Filter by rating (≥, =, ≤), pick/reject/unflagged, colour labels, keywords (any/all, including child keywords), camera, lens, capture date range, missing, sidecar-newer, has takes, and free text (filename, title, caption, keywords).
- Filters combine with the folder or collection selected in the sidebar.
- Manual collections (nested in collection sets), add/remove by drag or context menu.
- Smart collections: a saved filter, re-evaluated whenever shown.

**Out:**
- Face, AI or similarity search.

**Edge cases:**
- A filter over 100,000 images returns in under 200 ms (indexes on the filtered columns).
- Deleting a keyword used by a smart collection leaves the collection matching nothing for that term, with a warning badge.

## Phase 687.1: Query

- [x] M687.P1.T1 — Filter model and SQL builder
  - files: Engine/Photo/PhotoFilter.h, Engine/Photo/PhotoFilter.cpp (new), Engine/Photo/PhotoCatalog.cpp (indexes), Engine/CMakeLists.txt, Tests/PhotoFilter_Test.cpp (new)
  - approach: A `PhotoFilter` value type (the fields in Scope) with JSON serialisation (the smart-collection format) and a builder producing one parameterised SQL query over images (and takes for take-level fields), scoped to a folder subtree or collection. Add indexes for the filtered columns.
  - verify: gtest over a synthetic catalog: each filter field alone and combined returns the expected ids; JSON round-trips; a 100,000-image query under 200 ms in release.
  - size: L
- [x] M687.P1.T2 — Collections API
  - files: Engine/Photo/PhotoCatalog.h, Engine/Photo/PhotoCatalog.cpp, Tests/PhotoCatalog_Test.cpp
  - approach: Create, rename, nest, delete collections and sets; add/remove images; smart collections store `PhotoFilter` JSON in `smart_query` and evaluate through the builder.
  - verify: gtest: manual membership persists; a smart collection follows rating changes.
  - size: M

## Phase 687.2: Panel

- [x] M687.P2.T1 — Filter bar and collection sidebar
  - files: Gui/PhotoLibraryPanel.cpp, Gui/PhotoFilterBar.h, Gui/PhotoFilterBar.cpp (new), Gui/PhotoLibraryModel.cpp, Gui/CMakeLists.txt
  - approach: A collapsible filter bar above the grid with controls for each field (camera/lens/keyword pickers populated from the catalog), and sidebar sections Folders, Collections and Smart Collections; "Save as Smart Collection" from the current filter; drag tiles onto a collection to add.
  - verify: GUI script under Xvfb: filter rating ≥ 4 shows only those tiles; save as smart collection, rate another image 5 → it appears in the collection.
  - size: L

**Verification gate:** PhotoFilter_Test and PhotoCatalog_Test pass in ctest; the filter GUI script passes under Xvfb (remote gate with `--gui`); screenshots collected for the F45 - Photo Library UAT; PR CI green against the F45 branch.
