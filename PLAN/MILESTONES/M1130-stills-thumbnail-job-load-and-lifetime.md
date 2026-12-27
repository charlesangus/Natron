# M1130 - Stills Thumbnail Job Load And Lifetime

**Goal:** The Stills Library's background thumbnail job must not hurt session interactivity, must make visible progress, and must die with Natron.

**Context (user, 2026-12-27, seen while testing F65 - Edit Mode):** the stills thumbnail job uses far too much memory and CPU and makes the session less responsive; it doesn't exit when Natron is closed or killed; it ran a long time showing "0 of 2 thumbnails". The user asked for it to land as soon as possible because it makes every UAT annoying.

How it runs: a `QProcess` of `NatronRenderer --photo-thumbnail-worker <socket>` under `nice -n 19` (`Engine/Photo/PhotoThumbnailRenderer.cpp` ~886-944). It boots fully, then renders each take's whole graph at full resolution (`Engine/Photo/PhotoThumbnailWorker.cpp` ~350-422), with the downscale after the output (`Engine/Photo/RenderOutputAttach.cpp` ~428-463). Code references are to origin/main on 2026-12-27.

## Scope

**In:** the child dies with its parent (killed, crashed or quit); bounded threads, cache, CPU and I/O priority in the child; honest progress text.

**Out:** rendering thumbnails at reduced scale and keeping the child alive across preemption: M1134 - Faster Stills Thumbnails.

**Edge cases:** parent SIGKILLed while the child is SIGSTOPped (paused for a viewer render); parent exits through `_exit` or the watchdog.

## Phase 1130.1: Load and lifetime

- [x] M1130.P1.T1 — Child dies with its parent
  - size: M
  - files: Engine/Photo/PhotoThumbnailRenderer.cpp, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: in `startWorker`, `QProcess::setChildProcessModifier` calls `prctl(PR_SET_PDEATHSIG, SIGKILL)` and exits if `getppid()` is no longer the pid captured before the fork; it also sets nice 19 and idle I/O priority so every thread inherits them. No async-signal-unsafe calls in the modifier.
  - verify: gtest `AChildDiesWhenItsParentIsKilled`: a forked helper owning a renderer is SIGKILLed, and the worker pid is gone within 2 s, also while the child is SIGSTOPped.
- [x] M1130.P1.T2 — Kill the child on app quit
  - size: M
  - files: Engine/Photo/PhotoThumbnailRenderer.cpp/.h, Tests/gui/photo_library_background_thumbnails.py
  - approach: `QCoreApplication::aboutToQuit` → `cancelAll()` (SIGCONT then kill). Drop the `nice` wrapper since T1 sets the priority.
  - verify: the GUI script quits with a job running and finds no `--photo-thumbnail-worker` process left.
- [x] M1130.P1.T3 — Cap the child's resources
  - size: M
  - files: Engine/Photo/PhotoThumbnailRenderer.cpp/.h, Engine/Photo/PhotoThumbnailWorker.cpp, Tests/PhotoThumbnailRenderer_Test.cpp
  - approach: worker cache 256 MB; visible jobs at most min(4, ideal/4) threads; `OMP_NUM_THREADS`/`OIIO_THREADS` in the child's environment and OIIO's `threads` attribute in `handleJob`; still hashing on its own one-thread pool rather than the global pool renders size themselves by.
  - verify: `PhotoThumbnailRendererArguments` tests updated for the new cache, thread count and environment.
- [x] M1130.P1.T4 — Progress shows the running item and the paused state
  - size: M
  - files: Gui/PhotoLibraryModel.cpp, Gui/PhotoLibraryPanel.cpp, Engine/Photo/PhotoThumbnailRenderer.h
  - approach: "Rendering 1 of N" while a job runs, "paused while the viewer renders" while the child is stopped (expose `workerStopped()`).
  - verify: a `PhotoLibraryModel_Test` case on the message states.

**Verification gate:** release gate green with `PhotoThumbnailRenderer*` and `PhotoLibraryModel*` ctests, and `photo_library_background_thumbnails.py`, `photo_library_thumbnail_responsiveness.py`, `photo_raw_take.py` passing.

## Decisions

- 2026-12-27 — **Lifetime and load first, speed later (cat-pm, user asked for ASAP):** reduced-scale rendering (L) and not restarting the child on preemption (needs a policy call) move to M1134 - Faster Stills Thumbnails.
- 2026-12-27 — **OpenImageIO reads `OPENIMAGEIO_THREADS`, and OpenEXR has its own pool (M1130.P1.T3):** the child sets that variable plus OIIO's `threads` and `exr_threads` attributes, not `OIIO_THREADS`.
