# M950 - Background Take Thumbnails

F45 - Photo Library renders a take's thumbnail only when a tile asks for it: `PhotoLibraryModel` calls `PhotoThumbnailRenderer::request` (`Gui/PhotoLibraryModel.cpp`, the `_renderer.request` call near line 1044) for rows that are on screen, and the renderer renders them one by one in a hidden NatronRenderer child (`Engine/Photo/PhotoThumbnailRenderer.{h,cpp}`). A take that has not been shown shows the embedded raw preview or a placeholder, and a take that was just saved loses its thumbnail (`recordTakeSaved` in `Engine/Photo/PhotoTakes.cpp` calls `setTakeLatestVersion(..., dropThumbnails = true)`) until a tile asks again.

This milestone makes takes generate their own thumbnails in the background, as a low-priority process on one worker, so the Library fills in without scrolling and a saved take's thumbnail refreshes by itself. It ships with F45 (user, 2026-12-18; `DECISIONS/2026-12-18-f45-uat-round-2.md`). The user can turn it off and can regenerate every thumbnail.

## Scope

**In:**
- **A background request class in `PhotoThumbnailRenderer`.** Requests made by tiles (visible) keep their current newest-first queue and always go first. A separate background queue is fed by a catalog scan and served only when the visible queue is empty. It reuses the same child, hashing pool, cache key (`take:<sha1 of the file>`), error memory and viewer-busy hold. There is still exactly one child and one job at a time (the single worker).
- **Low priority.** The child process runs at the lowest scheduling priority (`setpriority`/nice 19 after start, or `nice` in the launch arguments), and the existing viewer-busy check (`anyViewerRendering`, which SIGSTOPs the child while any viewer renders) also covers background jobs. Interactive renders (viewer, Render, export) are never slowed by it beyond that.
- **The scan.** After a catalog opens or changes, and when the option turns on, the model enumerates takes whose stored thumbnail is missing or whose source key no longer matches their latest file (`PhotoCatalog::takesOfImage`, `PhotoCatalog::thumbnail`), and queues them in the background class. The scan is a bounded batch per event-loop turn, holds off while `holdCatalog` is on, and never blocks the GUI thread.
- **Invalidation on save.** `recordTakeSaved` already drops the take's cached thumbnails. A saved take is also queued for a background render, so its thumbnail refreshes without a tile request. The render of the take being worked on is requested again when the file changes, as `request` does for an active take today.
- **User option.** A Preferences knob `photoBackgroundThumbnails` ("Photo Background Thumbnails", default on) on the Projects page next to `photoDefaultTemplate` (`Engine/Settings.{h,cpp}`), with a getter `Settings::getPhotoBackgroundThumbnails()`. The Library menu (`PhotoLibraryPanel::Implementation::buildActions`, `Gui/PhotoLibraryPanel.cpp`) gains a checkable "Background Thumbnails" action bound to the same knob, and a "Regenerate Thumbnails" action. Regenerate drops the cached take thumbnails of the current view (selected tiles when there is a selection, else all listed images) and queues them.
- **Fast cancel.** Turning the option off, switching or closing the catalog, saving the take being rendered, and starting a Library job (import, rescan) clears the background queue and ends a background job's child at once (SIGCONT then kill, as `retireWorker(true)` does), not at its time limit. A visible request that arrives during a background job takes the child after the current job ends, and the background job is not abandoned half-way unless the child must be killed for one of the reasons above.
- **Progress visibility.** The Library status line shows "Thumbnails: n left" while background work is queued. It does not use a progress bar (user: renders and exports report to the regular progress panel, and the Library's own progress widget was removed; background thumbnails are not a user-started render and do not appear there).

**Out:**
- Preview files larger than the thumbnail (the loupe keeps its own render path): unchanged.
- More than one worker or a worker-count option: one worker, as the user asked.
- Thumbnails for images with no take: the embedded preview stays.
- Per-image priority or scheduling by rating: none.
- Rendering at night or on idle detection: none. The viewer-busy hold is the only yield rule.

**Edge cases:**
- **Option off:** no scan, no background queue. Tile-driven requests behave as before.
- **A take that cannot be rendered:** reported once per file content through the existing `KnownError` map. It is not queued again by the scan until its file changes.
- **Catalog busy (an import holds it):** the scan and stores defer, as the renderer's catalog calls already do.
- **Thousands of takes:** the queue is filled in batches from the scan; `kMaxQueued` (512) applies to visible requests only, and the scan keeps its own cursor so it never drops takes.
- **A save while the scan is running:** the saved take is queued again and its older job result is discarded by the key check.
- **A crashed child:** handled by the existing replacement and `kMaxStartFailures` logic, which also stops the scan from restarting children for ever.

**Assumptions:**
- `PhotoCatalog` can answer "which takes have no thumbnail or a stale source key" with a batched query, or the model can compare `takesOfImage` against `thumbnail` per image on a pool thread under `PhotoCatalog::PreemptibleReads`. T1 settles which.
- The child can be reniced from the parent after start. If `QProcess` offers no hook, the worker lowers its own priority at startup in `Engine/Photo/PhotoThumbnailWorker.cpp`.

## Phase 950.1: Background queue and scan

- [x] M950.P1.T1 — Catalog query for takes needing a thumbnail
  - files: Engine/Photo/PhotoCatalog.{h,cpp}, Tests/PhotoCatalog_Test.cpp
  - approach:
    - Add `PhotoCatalog::takesNeedingThumbnail(std::int64_t afterTakeId, int limit, std::vector<TakeThumbnailWork>* out)`. `TakeThumbnailWork` holds the image id, the take id and the take's latest version. It returns takes with no stored thumbnail at `PhotoThumbnailRenderer::kLongEdge`, ordered by take id, starting after the cursor.
    - Stale source keys cannot be known without hashing the file, so staleness is covered by `recordTakeSaved`'s existing drop: a changed take loses its row, which this query then finds.
    - Take rows of images with no project file (latest version below 1) are skipped.
    - It runs under `PhotoCatalog::PreemptibleReads` like other read paths and is refused while another holder has the catalog.
  - verify:
    - A gtest (bundled old gtest: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)`) builds a catalog with several takes, stores a thumbnail for one, and checks the query returns the rest in order, honours the cursor and limit, and returns the take again after `setTakeLatestVersion(..., true)` dropped its thumbnail.
  - size: M

- [x] M950.P1.T2 — Background class in PhotoThumbnailRenderer
  - files: Engine/Photo/PhotoThumbnailRenderer.{h,cpp}, Engine/Photo/PhotoThumbnailWorker.cpp, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach:
    - Add `requestBackground(std::int64_t imageId, std::int64_t takeId)`, `setBackgroundEnabled(bool)` and `clearBackground()`, plus `backgroundQueued()` for the status line and tests.
    - `serveNext()` takes from `_queue` first and from the background queue only when `_queue` is empty. A background request for a pair already queued, active or deferred is dropped (the same `_queued` set).
    - Mark `_activeRequest` as background. Lower the child's priority once, after start, to nice 19 (in `startWorker()`, or in `PhotoThumbnailWorker.cpp` when the parent cannot).
    - `clearBackground()` and `setBackgroundEnabled(false)` empty the background queue and, when the active job is background, call `retireWorker(true)` after `continueWorker()`, so no stopped child is left behind.
    - Keep `onViewerCheck` unchanged: it already holds every job, background or not, while a viewer renders.
    - Cancelling does not emit `thumbnailFailed`.
  - verify:
    - Extend `PhotoThumbnailRenderer_Test.cpp` (same gtest rules): a visible request made while background requests wait is served first; with the option off background requests are ignored; `clearBackground` ends a running background job without emitting a failure and the next visible request still renders; the child's nice value is 19 (read from `/proc/<pid>/stat`); a busy check that turns true stops the child during a background job.
  - size: L

- [x] M950.P1.T3 — Model scan, save hook and status
  - files: Gui/PhotoLibraryModel.{h,cpp}, Engine/Photo/PhotoTakes.{h,cpp}, Gui/Gui20.cpp, Tests/PhotoLibraryModel_Test.cpp
  - approach:
    - In `PhotoLibraryModel`, add `startBackgroundScan()` and `stopBackgroundScan()`. The scan walks `takesNeedingThumbnail` in batches of 64 on a timer tick, feeding `requestBackground`, and pauses while `_loading` or `_thumbnailReadsHeld` (the same condition as `holdCatalog`).
    - Start it when a catalog is set (`setCatalog`, near line 127), when the option turns on, and after a rescan or import finishes. Stop it when the option turns off or the catalog changes.
    - Add a notification for saves: `recordTakeSaved` keeps its signature and gains a process-wide callback `setTakeSavedObserver(std::function<void(const TakeName&)>)` in `PhotoTakes.h`, called after a successful record (including the queued path). The model's observer resolves the take's image and take ids (`imageIdForPath`, `takesOfImage`) and calls `request` for visible rows or `requestBackground` otherwise. `Gui20.cpp`'s save path (the `recordTakeSaved` call near line 1143) needs no change beyond that.
    - Expose `backgroundRemaining()` and a `backgroundChanged()` signal so the panel can update its status text.
  - verify:
    - A model gtest opens a catalog with takes and no stored thumbnails and checks they all arrive without any `data()` request for their rows; saving a take through `recordTakeSaved` queues it again and a new thumbnail arrives; turning the option off stops further renders.
  - size: L

## Phase 950.2: Option, menu and GUI check

- [x] M950.P2.T1 — Preferences knob and Library menu actions
  - files: Engine/Settings.{h,cpp}, Gui/PhotoLibraryPanel.{h,cpp}, Gui/PhotoLibraryModel.{h,cpp}
  - approach:
    - Add the `photoBackgroundThumbnails` knob ("Photo Background Thumbnails", default on) on `_projectsPage` after `photoDefaultTemplate`, with a tooltip that says what runs, at what priority, and that it pauses while a viewer renders. Add `getPhotoBackgroundThumbnails()`. Settings are saved and restored through the same path as the neighbouring knobs.
    - In `PhotoLibraryPanel::Implementation::buildActions`, add a checkable "Background Thumbnails" action that reads and writes the knob, and a "Regenerate Thumbnails" action that drops the cached take thumbnails of the selected tiles (or all listed images) through the catalog, then queues them with `requestBackground` (visible rows with `request`).
    - Changing the knob in either place updates the other, and calls `setBackgroundEnabled` on the model's renderer.
    - Show "Thumbnails: n left" in the existing `photoLibraryStatus` label while `backgroundRemaining()` is above zero. User-facing text names no other application.
  - verify:
    - Settings round-trip is covered by the existing settings tests extended with the new knob, and the panel actions by the GUI script in P2.T2 (no panel gtest exists).
    - Knob and action labels match the script names.
  - size: M

- [x] M950.P2.T2 — GUI script with screenshots
  - files: new Tests/gui/photo_library_background_thumbnails.py (follows Tests/gui/photo_library_thumbnail_responsiveness.py and its guitest.py helpers)
  - approach:
    - Build a few dozen small JPEGs, each with its own take file, open a catalog and import them, with the grid not scrolled and the first rows only visible.
    - With the option on, wait until the model reports every take rendered (`natronPhotoLibraryRendered`) without scrolling, and check that rows that were never on screen have thumbnails. Save a screenshot of the grid mid-fill and one when complete, with `gt.shot`.
    - Save a take with a visibly different graph (for example a Grade) and check its tile refreshes with no interaction. Screenshot before and after.
    - Turn the option off through the Library menu action, save another take, and check no render starts. Use "Regenerate Thumbnails" and check the take renders again.
    - Check the GUI stays responsive during the fill: no gap over 100 ms in a timer-driven scroll, as the responsiveness script does.
    - Check the child's nice value is 19, and that it is stopped (state `T` in `/proc`) while a viewer renders.
    - Screenshots are 1920x1080 scale 1.
  - verify: the script passes under Xvfb locally or through a remote `--gui Tests/gui/photo_library_background_thumbnails.py` gate run, and the screenshots exist in the gate output.
  - size: M

**Verification gate:**
- A remote build.sh gate passes with `--tests --gui Tests/gui/photo_library_background_thumbnails.py` (plus the existing `photo_library_thumbnail_responsiveness.py`). The tests cover `ctest -R 'Photo'`.
- The UI screenshots (Library menu with both actions, the grid filling in without scrolling, the status line, and the Preferences knob) are shared with the user, one file per screenshot, and the user approves before this milestone is checked off.
- It ships inside F45 - Photo Library, so the F45 round 3 UAT AppImage includes it and its steps `.md` lists the option and Regenerate Thumbnails.

## Decisions

- 2026-12-18 — Takes generate their Library thumbnails in the background on their own, as a low-priority process, for example one thread; it is a thumbnail/preview generation option and process, and it ships with F45 (user; `DECISIONS/2026-12-18-f45-uat-round-2.md`).
- 2026-12-18 — The worker is the existing hidden NatronRenderer child, reniced, with the existing viewer-busy SIGSTOP hold as the yield rule (planner default, open to change at UAT).
- 2026-12-19 — Two product gaps found by the GUI check and fixed here (ec99e267ee). Import now syncs the takes beside its images (`PhotoCatalog::syncFolderTakes`), so they get background thumbnails without a Rescan. Saving a take records its file mtime, so a Rescan no longer re-renders every Natron-saved take.
- 2026-12-19 — Gate 50434264028 green: ctest 1428/1428 and 8 photo GUI scripts (background thumbnails 271/271; fill of 100 takes in 12.4 s, max UI gap 17 ms; the child is SIGSTOPped while a viewer renders).
- 2026-12-19 — Review round 1 (Codex, PR #720; 9 findings, all fixed in 88dbd09694). Deviation from this file's approach: a visible request now preempts a running background render after a 1 s grace (kill and requeue at the front), instead of letting it run to the end. This follows the user's 'low-prio' intent: background work never starves visible tiles. Copy-mode import does not carry take projects; that needs Read/Write path repointing and would be a separate feature.
- 2026-12-19 — Merged into feature/f45-photo-library as 4d99de6724 (PR #720; PR CI 50450103219 green; two review rounds: Codex 9 fixed, Claude 6 fixed).
