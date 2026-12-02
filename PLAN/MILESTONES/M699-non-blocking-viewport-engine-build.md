# M699 - Non-Blocking Viewport Engine Build

M696 - Cycles Engine Construction Race serialises every `UsdImagingGLEngine` construction and destruction under one process-wide lock (`EngineLifecycle`, `Engine/Nodes/Scene/EngineLifecycle.{h,cpp}`), because USD's per-engine instance tracker and `HfPluginRegistry`'s reference counts are unlocked. A Cycles or MoonRay delegate's destructor, which ends its session, runs under that lock. So the 3D viewer's engine build (`SceneViewport`'s engine creation on its render thread) can wait behind another thread's Cycles teardown, and the GUI paint waits on that render thread. The user accepted that stall for M696 on condition of this follow-up (user, 2026-12-01). Viewer stalls are not an acceptable known limitation.

## Scope

**In:**
- Build and destroy the viewport's engines (main and selection) off the paint path. Paint never waits on a thread that may hold or wait for the lifecycle lock.
- Until the new engine is ready, keep showing the last frame, or an empty viewport when there is none, and show the existing "Updating scene" stale cue.
- A test that holds the lifecycle lock from another thread and checks that the viewer still paints within a frame budget.

**Out:**
- Removing the process-wide lock or patching USD.
- Making delegate teardown itself faster.

**Edge cases:**
- **A delegate switch while a build is in flight:** the stale build is discarded when it finishes, and destroyed off the paint path.
- **Viewer closed while a build is in flight:** close doesn't wait on the lock; the engine is destroyed when the build ends.
- **Selection picking before the selection engine exists:** the pick returns no hit and is retried, or waits off the GUI thread; it never blocks paint.

## Phase 699.1: Async engine build

- [x] M699.P1.T1 — Build and release viewport engines off the paint path
  - files: `Gui/SceneViewport.{h,cpp}` (engine creation and the selection engine, the render thread hand-off, the stale cue), `Engine/Nodes/Scene/EngineLifecycle.{h,cpp}` (a try-lock or "busy" query if needed), `Engine/Nodes/Scene/HydraRenderImpl.{h,cpp}` (shared engine factory)
  - approach: Find every place the viewport creates, swaps or deletes a `UsdImagingGLEngine` (main and selection). Move creation to a worker task that publishes the finished engine to the render thread through an atomic swap. Move deletion to a worker that takes the `EngineLifecycle` Deleter. The render thread checks for a ready engine without blocking; while none is ready, it presents the last frame and keeps the stale cue up. Any GUI-thread wait on the render thread must have nothing behind it that can wait for the lifecycle lock.
  - verify: existing viewport GUI scripts (m205_object_select, m226_scene_hierarchy, m248_render_delegates, m254_progressive_viewer) pass; delegate switch in the viewer still swaps renderers.
  - size: L
- [x] M699.P1.T2 — Test that paint survives a held lifecycle lock
  - files: `Engine/Nodes/Scene/EngineLifecycle.{h,cpp}` (a test hook to hold a Section from another thread), a Gui test (`Tests/gui/` script or a Gui gtest beside the existing SceneViewport tests)
  - approach: Hold an `EngineLifecycle` Section from a helper thread for several seconds, trigger a viewport engine rebuild (delegate switch), and check that the viewport keeps painting with no paint call over the frame budget (e.g. 100 ms). Then release, and check the new engine draws.
  - verify: the test fails on main (paint waits behind the held lock) and passes with T1.
  - size: M

## Decisions

- 2026-12-01 — Filed from M696 review round 1 (user): ship M696 with the teardown under the lock, and fix the viewer stall here.

- 2026-12-01 (PM) — Departure from T1's approach: engines are not built on a worker, because Storm engines belong to the GL context they are built in. Instead the viewport only try-locks `EngineLifecycle` (`tryRun`, `Section(std::try_to_lock)`). A busy lock defers the build: it keeps the last frame, shows the "Updating scene" cue and retries every 40 ms. An engine it can't delete is parked and deleted later. Picks return no hit while busy. Waits remain only when the GL context itself goes. Remaining indirect waits (StormGLSection, HydraRenderImpl's engineMutex) and the risk of retry starvation are for review. Implemented in 4f939bbc16.
- 2026-12-02 (user) — In unthreaded render mode, closing a 3D viewer or losing its GL context still waits on the GUI thread while the Storm engine is torn down: merge M699 and file a follow-up to make that non-blocking too.
- 2026-12-02 (PM) — Merged to main as bf4e8595b1 (PR #469) after two consecutive green PR CI runs (46845754222 attempts 1 and 2). Main (F1 - VDB Volumes) was merged in first; the test `render()` helper now retries while the engine build is deferred.
