# M709 - Non-Blocking Unthreaded Viewer Close

In unthreaded render mode, closing a 3D viewer or losing its GL context still waits on the GUI thread while the Storm engine is torn down: the `EngineLifecycle` section is taken on the GUI thread in `SceneViewport`'s close and context-loss paths. Threaded mode never blocks since M699 - Non-Blocking Viewport Engine Build. Inbox 2026-12-02T14:00 (user decision on M699: merge, file this follow-up).

## Scope

**In:**
- Close and context loss in unthreaded mode don't wait on the GUI thread: retire the engine (detach it from the viewport) and destroy it later — on the next idle tick with the shared context bound, or on a worker that can bind it — never blocking the event loop behind a running build or render.
- A GUI script that, in unthreaded mode, closes a 3D viewer while its engine is building and checks the event loop stays responsive (a timer keeps firing on schedule) and nothing crashes; same for a context-loss path if the script harness can trigger one.

**Out:**
- Threaded mode (already non-blocking).

## Phase 709.1: Fix

- [ ] M709.P1.T1 — Retire the unthreaded engine on close/context loss and destroy it later
  - files: `Gui/SceneViewport.cpp` (close, `aboutToBeDestroyed`/context-loss handlers, `EngineLifecycle`, M699's threaded retire path), `Gui/SceneViewport*.h`, M699's GUI script under `Tests/gui/` as the model (`git log --oneline -5 --grep M699`)
  - approach: Reuse M699's retire mechanism for the unthreaded path. The deferred destroy must bind a context that is still valid (the shared/global context), and the GL resources must not outlive it; record the choice in Decisions.
  - verify: the new GUI script passes in the gate (`--gui`), and the M699 script still passes.
  - size: M

## Decisions
