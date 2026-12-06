# M690 - Paste Develop Graph

Member of F45 - Photo Library. Copy one take's graph and paste it onto a selection of images (user, 2026-11-30): each target gets the source graph as the next version of its current take (or v001 of its main take if it has none), with the Read that pointed at the source image re-pointed at the target. Undo removes the whole batch.

## Scope

**In:**
- Copy Develop / Paste Develop on the Library panel (context menu and Ctrl+Shift+C / Ctrl+Shift+V while the panel has focus).
- Undo of the last paste batch.

**Out:**
- Pasting selected nodes only (user chose whole-graph paste).

**Edge cases:**
- Only Read nodes whose file is the source image are re-pointed; other Reads (overlays, LUT images) are kept as they are.
- A target that is the currently open project's take: the paste writes the new version but does not reload the open project; the user is told.
- Pasting onto a missing image is skipped and reported.

## Phase 690.1: Paste

- [x] M690.P1.T1 — Paste a take graph onto images as new versions
  - files: Engine/Photo/PhotoTakes.h, Engine/Photo/PhotoTakes.cpp, Tests/PhotoTakes_Test.cpp
  - approach: `pasteDevelop(sourceTakeFile, targets)` loads the source project once, and per target writes the next version of its current take (via M684's naming) with Reads re-pointed as in Edge cases, updating the catalog. Returns a batch record (files written, previous latest versions) for undo; `undoPaste(batch)` deletes those files and restores the catalog rows.
  - verify: gtest: paste onto three images (one with takes, two without) → v002 on the first, v001 on the others, each Read pointing at its own image and a second unrelated Read unchanged; undo removes exactly those files and restores latest versions.
  - size: M
- [x] M690.P1.T2 — Copy/Paste Develop actions in the panel
  - files: Gui/PhotoLibraryPanel.cpp
  - approach: Actions and panel-scoped shortcuts calling P1.T1 for the current tile and the selection, with an Undo Paste Develop action for the last batch; thumbnails of the targets re-render through M686's invalidation.
  - verify: GUI script under Xvfb: copy develop from a tile, paste onto two → both show a new take version; undo → gone.
  - size: M

**Verification gate:** PhotoTakes_Test passes in ctest; the paste GUI script passes under Xvfb (remote gate with `--gui`); PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — Whole-graph paste as a new version (user).
- 2026-12-06 — **Implementation choices (implementer; confirm at F45 UAT):** a tile with no take gets v001 of its main take; the copied-from tile and duplicates are skipped; the version is one past the higher of the catalog's latest and what is on disk, never overwriting; undo keeps any pasted file changed since and reports it, and points the take back at the highest version left (or deletes a take row the paste created, via a new `PhotoCatalog::removeTake`). Ctrl+Shift+C/V are handled by the tile grid (main-menu shortcuts would fire anywhere). Project load/save must run on the main thread, so files are written on the GUI thread one target per event-loop turn with a progress bar; catalog writes and undo run on the job worker. No modals: skips and the open-window note go to the status line. Known gap: a non-source Read with a relative path would resolve elsewhere when pasted onto an image in another folder. Code: f01dffa9fc.
- 2026-12-06 — Review r1: 8 fixed, 1 partial (undo bound to its catalog; a develop with no Read of its image is refused; input paths written absolute; per-turn catalog reads). Gate g2 green for M690's checks (VolumeRenderCycles StageRate flake, M811's, passed on rerun). User approved the screenshot; merge on green, then ship F45.
