# M709 - Non-Blocking Unthreaded Viewer Close

In unthreaded render mode, closing a 3D viewer or losing its GL context still waits on the GUI thread while the Storm engine is torn down: the `EngineLifecycle` section is taken on the GUI thread in `SceneViewport`'s close and context-loss paths. Threaded mode never blocks since M699 - Non-Blocking Viewport Engine Build. Inbox 2026-12-02T14:00 (user decision on M699: merge, file this follow-up).

## Scope

**In:**
- Close and context loss in unthreaded mode don't wait on the GUI thread: retire the engine (detach it from the viewport) and destroy it later — on the next idle tick with the shared context bound, or on a worker that can bind it — never blocking the event loop behind a running build or render.
- A GUI script that, in unthreaded mode, closes a 3D viewer while its engine is building and checks the event loop stays responsive (a timer keeps firing on schedule) and nothing crashes; same for a context-loss path if the script harness can trigger one.

**Out:**
- Threaded mode (already non-blocking).

## Phase 709.1: Fix

- [x] M709.P1.T1 — Retire the unthreaded engine on close/context loss and destroy it later
  - files: `Gui/SceneViewport.cpp` (close, `aboutToBeDestroyed`/context-loss handlers, `EngineLifecycle`, M699's threaded retire path), `Gui/SceneViewport*.h`, M699's GUI script under `Tests/gui/` as the model (`git log --oneline -5 --grep M699`)
  - approach: Reuse M699's retire mechanism for the unthreaded path. The deferred destroy must bind a context that is still valid (the shared/global context), and the GL resources must not outlive it; record the choice in Decisions.
  - verify: the new GUI script passes in the gate (`--gui`), and the M699 script still passes.
  - size: M

## Decisions
- 2026-12-02 (PM, from the implementer) — Unthreaded release tries once in the dying context with try-locks only; engines it can't destroy go to an `EngineGraveyard` that retries every 40 ms from the event loop (viewer/stage lock, Storm GL section and lifecycle section all try-locked, so never during a layer write). Each share group gets its own keeper `QOpenGLContext` + `QOffscreenSurface`, created on the main thread sharing with the dying widget context, which keeps buffers/textures/programs alive for the deferred destroy (VAOs/FBOs died with the widget context; deleting their names elsewhere is a no-op). A closed view's renderer is kept until its engines go. On `aboutToQuit` leftovers are destroyed with waiting; batches left after the event loop has returned are leaked (their context may be gone). No preference forces unthreaded mode, so tests use the `NATRON_SCENE_VIEWPORT_UNTHREADED=1` environment hook. The one remaining GUI-thread wait is the stage mutex during a layer write, as before.
- 2026-12-02 (PM, review round 1) — The keeper context is created and first made current inside the floating-point trap guard. If it can't be made, the batch stays buried and each tick tries again from another live context of the share group; a gone share group means its objects are gone, so the engines are leaked with a warning (no GUI-thread wait). The graveyard registers an `EngineLifecycle::TryWaiter` so waiting lifecycle users give way to it (the stage lock and Storm GL section have none; it logs after ~10 s held up), leaks a grave after 25 consecutive context failures, and stops its timer when empty. At quit, leftover graves are leaked and their closed views released so worker/load threads are joined. Known limits: leaked engines still receive stage notices (the stage scene index is private to `UsdImagingGLEngine`); the release still takes the stage lock exclusively, as before.
- 2026-12-02 (PM) — Merged as PR #489 (9c48101125) after two green PR CI attempts on run 46958626770.
