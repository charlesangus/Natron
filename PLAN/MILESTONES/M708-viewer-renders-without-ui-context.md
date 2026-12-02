# M708 - Viewer Renders Without UI Context

`Engine/ViewerInstance.cpp` has 24 unguarded `_imp->uiContext->` uses that assume the UI context (the 2D `ViewerGL`) outlives renders. A render still preparing or publishing a frame when the context is cleared — viewer close, project close, app teardown — dereferences null and segfaults. Inbox 2026-12-01T06:00 (found fixing SchedulerAbortLatency on M514; item 2 moved to M697.P1.T4).

## Scope

**In:**
- Every `uiContext` use on a render or scheduler thread is safe when the context is cleared concurrently: take a local copy under whatever guards `uiContext` (or make the pointer atomic/guarded if nothing does) and return/abort the frame when it is null. Main-thread-only uses that run before teardown may keep a direct dereference if that is provably safe; say which in Decisions.
- Clearing the context aborts the viewer's renders first, so a render doesn't keep preparing a frame for a viewer that is gone (reuse the existing abort path; it must not block the UI thread waiting).
- A test that clears the UI context while a viewer render is in flight (the M697/M698 stop-window hooks in `Tests/SchedulerAbortLatency_Test.cpp` are the model) and passes without a crash.

**Out:**
- The 3D `SceneViewport` (M699 - Non-Blocking Viewport Engine Build).

## Phase 708.1: Fix

- [x] M708.P1.T1 — Guard the viewer's UI context against concurrent clearing
  - files: `Engine/ViewerInstance.{h,cpp}` (`uiContext`, `setUiContext`/clear, every `_imp->uiContext->`), `Engine/ViewerInstancePrivate.h`, `Gui/ViewerGL.cpp` (where it clears the context on destruction), `Tests/SchedulerAbortLatency_Test.cpp`
  - approach: Classify each use by thread. Make reading the context race-free (a QPointer read on another thread is not enough). Render-thread users take a snapshot and bail when it is null; clearing aborts renders and the frame is dropped. No UI-thread waits.
  - verify: new test clears the context mid-render (and right before a frame publishes) with no crash; ctest green.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer) — `uiContext` is an atomic pointer written only on the main thread under `uiContextMutex`; off-main-thread callers go through `withUiContext`, holding the lock for that one short call (a bare snapshot could dangle, since the ViewerGL is deleted right after the clear). Main-thread uses read it directly with a null check (the main thread is the only writer); `updateViewer` drops a frame published after the clear. `invalidateUiContext()` clears, then aborts every render (oldest included), the engine without restart, and the running placement plan, none of which waits. The context is cleared by `ViewerTab::~ViewerTab`, not ViewerGL. `withUiContext` takes the lock only off the main thread. The handoff compile runs after the lock is released: under it a render takes only `handoffPreparer()`, a function holding the device, not the ViewerGL.
- 2026-12-02 (PM) — Merged as PR #488 (5b7ff9bf23) on run 46951160064: attempt 2 green; attempt 1's only failure was the known MoonRay progressive-test flake (diagnosed unrelated, fixed by M711), merged past it per the user's standing rule.
