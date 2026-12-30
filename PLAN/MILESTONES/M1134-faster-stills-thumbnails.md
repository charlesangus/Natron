# M1134 - Faster Stills Thumbnails

**Goal:** Stills thumbnails render quickly and with little memory. The thumbnail child renders each take's output at the coarsest mipmap level that still covers the thumbnail, uses Fast zoomed-out demosaic, and survives a visible request taking over instead of being killed and rebooted.

**Context (checked at afbce13281):** writers always render at level 0 (`Engine/OutputSchedulerThread.cpp:2212-2214` `runWriterView`; NativeWrite sizes to the full-scale format, `Engine/Nodes/IO/NativeWrite.cpp:2394-2440`). The worker only needs pixels: today it writes a half EXR, reads it back and builds the JPEG (`Engine/Photo/PhotoThumbnailWorker.cpp:394-422`, `writeDisplayThumbnail` ~213). `renderNodeImage(node, time, view, mipmapLevel, pixelRect, layer, &rendered, abortInfo)` (`Engine/NodeColorSampler.h:53`) renders any node at a level, synchronously and abortably, so the plan drops the Write path. RawDemosaic's render-scale switch is `refreshZoomedOutDemosaic` (`Engine/Nodes/Raw/RawDemosaic.cpp` ~276-283); Fast is choice 0 and the default (`Engine/Settings.cpp:1462-1472`), but the child loads shared preferences, so a user's Full reaches it. The child reads its socket only between jobs (`PhotoThumbnailWorker.cpp:436-458`); `onPreempt` kills it after a 1 s grace, max 2 preemptions (`PhotoThumbnailRenderer.cpp:438-463`, `.h:111-112`). Fixtures: `Tests/fixtures/raw/canon-eos-5d-mark-iii.cr2` (`bayerFixture()`, `Tests/Native/RawFixtures.h:59`) and `fujifilm-x-pro2-14bit-uncompressed.raf` (X-Trans). `kTakeThumbnailLongEdge = 512` (`PhotoCatalog.h:67`), so the 5760-wide CR2 renders at level 3.

## Scope

**In:**
- reduced-scale rendering of the take's output through `renderNodeImage`, with no Write node and no EXR round trip;
- Fast zoomed-out demosaic in the child only;
- a `CANCEL` message, so a preempted child is reused;
- before/after time and peak RSS measurements;
- gtests and GUI checks.

**Out:**
- mipmap-level rendering for Write nodes and `runWriterView`;
- the Reformat stage of `attachOutputs` for real exports;
- clearing the background, `cancelAll` and quitting, which still kill the child (M1130 behaviour);
- GPU rendering in the child.

**Edge cases:**
- A source smaller than 512 px, or a take cropped below it, renders at level 0.
- Non-square pixels: the long edge is measured after pixel-aspect correction.
- A data window bigger or smaller than the display window: only the display window is kept, as today.
- A take whose nodes lack render-scale support still renders correctly, just at full resolution, through renderRoI's own downscale.
- A cancel sent to a SIGSTOPped child: the parent sends SIGCONT first.
- A cancel that arrives after the job has finished: the child answers the job's `OK`/`ERR` and the parent treats that as the answer.
- A child that never acknowledges: it is killed after `kCancelTimeoutMs`, as today.

**Assumptions:**
- Setting `saveSettings` to false in the child stops the Fast override from ever reaching the shared settings file (P1.T4 checks it byte-for-byte).
- `renderNodeImage` on the child's main thread aborts promptly through `AbortableRenderInfo::setAborted()` once pixels are rendering.

## Phase 1134.1: Reduced-scale render

- [x] M1134.P1.T1 — Baseline: time and peak RSS per thumbnail
  - files: Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: Add `DISABLED_MeasuresThumbnailTimeAndPeakRss`. It builds a library holding the CR2 and RAF fixtures through the real child, with `setIdleTimeoutMs` large. For each it records the wall time from `request` to `thumbnailReady`: cold (first job, boot included) and warm (a second take). It reads the child's `VmHWM` from `/proc/<pid>/status` after each job. It also times a visible request made 0.5 s into a background render, and prints one parseable line per number. Bundled gtest is old: `DISABLED_`, no `GTEST_SKIP`.
  - verify: `--gtest_also_run_disabled_tests --gtest_filter=*MeasuresThumbnail*` on main prints all the numbers; the PM records them under `## Decisions` as the baseline. Run with nothing else in the container.
  - size: M
- [x] M1134.P1.T2 — Thumbnail mipmap level
  - files: Engine/Photo/PhotoThumbnailWorker.h/.cpp, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: Add `unsigned thumbnailMipmapLevel(int displayLongEdge, int longEdge)`: the largest L with ceil(edge / 2^L) >= longEdge, 0 when edge <= longEdge. The caller passes the PAR-corrected display long edge.
  - verify: a `PhotoThumbnailMipmapLevel` gtest with cases 5760→3, 6000→3, 1024→1, 1023→0, 512→0, 100→0, and anamorphic PAR 2.
  - size: M
- [x] M1134.P1.T3 — Render the take's output directly at that level
  - files: Engine/Photo/PhotoThumbnailWorker.cpp/.h, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: In `renderTakeThumbnail`, keep `selectOutput` but drop `attachOutputs`, the Write, the temporary EXR and the OIIO read-back. Take the format from `getNodeImageWindow` on the chosen output and pick L with P1.T2. Call `renderNodeImage(output, frame, ViewIdx(0), L, displayWindowAtL, RGBA, &rendered, abortInfo)`. Box-resize the display window to the long edge in linear float, then reuse `writeDisplayThumbnail`'s display-transform and JPEG code, refactored to take a float buffer and its bounds. Pass an optional `AbortableRenderInfoPtr` in (used by P2.T1). Return the level and rendered size through an optional info out-param for tests.
  - verify: `PhotoThumbnailRenderer*` ctests stay green (cropped shape, display transform, raw bake never written, OIIO thread cap — re-target that test if the Write is gone). New `ARawTakeThumbnailRendersAtAReducedLevel` on the CR2 asserts level 3, a 512 px JPEG and no file in the temp dir besides the JPEG.
  - size: L
- [x] M1134.P1.T4 — Fast zoomed-out demosaic in the child
  - files: Engine/Photo/PhotoThumbnailWorker.cpp/.h, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: In a new `applyWorkerSettings()`, called next to `applyWorkerCacheBudget` in `runPhotoThumbnailWorker`, call `setSaveSettings(false)` first, then set `zoomedOutDemosaic` to `fast` before any take loads. Child only.
  - verify: a gtest that saves Full, calls `applyWorkerSettings()`, and checks `isZoomedOutDemosaicFull()` is false, a RawDemosaic node in a loaded CR2 take reports `eSupportsYes`, and the settings file on disk is byte-identical. Restore the setting afterwards.
  - size: M

## Phase 1134.2: Child survives preemption

- [x] M1134.P2.T1 — Child honours `CANCEL <id>`
  - files: Engine/Photo/PhotoThumbnailWorker.cpp
  - approach: The job stays on the main thread (project load and node creation need it). A reader thread does blocking `read()`s on a `dup()` of the socket descriptor and queues `JOB` lines. On `CANCEL\t<id>` matching the running job it calls `setAborted()` on that job's abortInfo. An aborted job replies `CANCELLED\t<id>\n`. Abort is checked between load, render and encode. EOF ends the process as today. No `QLocalSocket` from the reader thread.
  - verify: a gtest drives the worker loop over a socket pair with a slow take (a heavy graph that stays slow at render scale). It sends `CANCEL` 0.5 s in and expects `CANCELLED` within 2 s; a following `JOB` then renders `OK` on the same process.
  - size: L
- [x] M1134.P2.T2 — Preempt by cancel and reuse the child
  - files: Engine/Photo/PhotoThumbnailRenderer.cpp/.h, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: After the grace period, `onPreempt` calls `continueWorker()` if needed, sends `CANCEL` and enters a new `eCancelling` stage. On `CANCELLED`, `OK` or `ERR` for that id it requeues the background request (an `OK` is delivered, not thrown away) and dispatches the visible request to the same child. No answer within `kCancelTimeoutMs` (3000) → `retireWorker(true)`. Keep `kMaxPreemptions`. Update the class comment (`.h:90-104`).
  - verify: `AVisibleRequestTakesTheChildFromABackgroundRender` expects `workerStartCount() == 1` and the background pid still alive. New `AChildThatIgnoresTheCancelIsKilled` SIGSTOPs the child and expects the kill and the visible render. `ABackgroundRenderPreemptedTwiceIsLeftToFinish` stays green.
  - size: L

## Phase 1134.3: Verify and measure

- [x] M1134.P3.T1 — GUI check for raw thumbnails and the take-over
  - files: Tests/gui/photo_library_background_thumbnails.py
  - approach: Add the CR2 fixture to the imported set and assert its tile renders within a bound the P1.T1 numbers support. While a heavy background take renders, make a visible Regenerate. Assert the thumbnail child's pid is unchanged across it (`find_worker` reads /proc), the visible tile renders first, and the event loop never has a gap over `MAX_GAP_MS`.
  - verify: passes in the gate's `--gui` run, along with `photo_library_thumbnail_responsiveness.py` and `photo_raw_take.py`.
  - size: M
- [x] M1134.P3.T2 — After: re-run the measurement
  - files: Tests/PhotoThumbnailRenderer_Test.cpp (run only)
  - approach: Run P1.T1's test on the branch under the same conditions; the PM records the before/after table in `## Decisions`.
  - verify: warm CR2 time and child VmHWM drop clearly from the baseline, and the visible-during-background latency no longer includes a boot. Numbers reported, not a timing gate.
  - size: S

**Verification gate:** release gate green with the `PhotoThumbnailRenderer*`, `PhotoThumbnailMipmapLevel*` and `PhotoLibraryModel*` ctests, with `photo_library_background_thumbnails.py`, `photo_library_thumbnail_responsiveness.py` and `photo_raw_take.py` passing (`--gui`), and with the before/after table recorded in `## Decisions`.

## Decisions
- 2026-12-30 — Take-over (user): a visible request preempts a background render with a `CANCEL` message to the child (option A), killing it only if it does not answer within `kCancelTimeoutMs`. Rejected: queueing behind the background job; kill plus a warm spare child.
- 2026-12-30 — Writers stay at level 0; the worker renders the output node through `renderNodeImage` at a mipmap level instead of through a Write (consultant scouting).
- 2026-12-30 — Thumbnails render only at the resolution they need, never at full resolution (user); P1.T2/P1.T3 cover it.
- 2026-12-30 — Code b98aeae311 (P1.T1, measurement in its own Tests/PhotoThumbnailMeasure_Test.cpp) and 46faad5a53 (rest) on m1134-faster-stills-thumbnails; not yet built. Level uses exact division (matches the listed cases; the ceil formula gave 1023→1). Slow take for cancel tests is a 512x512 Median 60, since a level-0 source cannot shrink.
- 2026-12-30 — Baseline on main (run 52786043398, GitHub runner): CR2 cold 6759 ms / warm 6349 ms / visible-during-background 7707 ms, child VmHWM ~1.39-1.41 GB; RAF cold 8247 / warm 7798 / visible 9407 ms, VmHWM ~1.37 GB. On main the visible-during-background case showed 1 child start (no kill observed in that window).
- 2026-12-30 — After (gate 2, run 52786215003, 4c1b9aa04a): CR2 cold 2184 / warm 146 / visible 149 ms, VmHWM 774 MB; RAF cold 2284 / warm 152 / visible 157 ms, VmHWM 799 MB. Background now finishes before the visible request in the measurement, so the cancel path is covered by its gtests only. Gate 2 green: 4/4 ctest suites, GUI background_thumbnails 309/0, thumbnail_responsiveness 420/0, raw_take 67/0.
- 2026-12-30 — Gate 3 green on 35a6d9d84b (review fixes 47841aff50 + main merge), run 52793901005: 4/4 ctest suites; GUI background_thumbnails 310/0, thumbnail_responsiveness 420/0, raw_take 67/0. Review round 1 replies posted (8 fixed); PR #899 marked ready.
- 2026-12-30 — PR CI 52819736477 green; main had moved 2 commits (M1179, F34) with no shared files and a clean merge, so merged without a rebase (user rule: merge if main moved disjointly). Squash-merged as bbb83d0dc3.
