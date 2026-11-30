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

- [ ] M690.P1.T1 — Paste a take graph onto images as new versions
  - files: Engine/Photo/PhotoTakes.h, Engine/Photo/PhotoTakes.cpp, Tests/PhotoTakes_Test.cpp
  - approach: `pasteDevelop(sourceTakeFile, targets)` loads the source project once, and per target writes the next version of its current take (via M684's naming) with Reads re-pointed as in Edge cases, updating the catalog. Returns a batch record (files written, previous latest versions) for undo; `undoPaste(batch)` deletes those files and restores the catalog rows.
  - verify: gtest: paste onto three images (one with takes, two without) → v002 on the first, v001 on the others, each Read pointing at its own image and a second unrelated Read unchanged; undo removes exactly those files and restores latest versions.
  - size: M
- [ ] M690.P1.T2 — Copy/Paste Develop actions in the panel
  - files: Gui/PhotoLibraryPanel.cpp
  - approach: Actions and panel-scoped shortcuts calling P1.T1 for the current tile and the selection, with an Undo Paste Develop action for the last batch; thumbnails of the targets re-render through M686's invalidation.
  - verify: GUI script under Xvfb: copy develop from a tile, paste onto two → both show a new take version; undo → gone.
  - size: M

**Verification gate:** PhotoTakes_Test passes in ctest; the paste GUI script passes under Xvfb (remote gate with `--gui`); PR CI green against the F45 - Photo Library branch.

## Decisions

- 2026-11-30 — Whole-graph paste as a new version (user).
