# M666 - Viewer UI Context Teardown Race

Found in M514's gate18: `SchedulerAbortLatency` (`Tests/SchedulerAbortLatency_Test.cpp`, added by M199 - Remove Legacy Scheduler) segfaults now and then in `TearDown()` (~457). TearDown calls `_viewer->invalidateUiContext()` before `Project::reset()` quits the engine, while the playback scheduler is still preparing a frame. `ViewerInstance::preparePlaybackFrame` (`Engine/ViewerInstance.cpp` ~5047, called from `Engine/OutputSchedulerThread.cpp` ~2727) checks `_imp->uiContext` once (~5112) and uses it again later (~5125). Other functions on the same scheduler path dereference it with no check and no lock:
- `getRenderViewerArgsAndCheckCache` (~3401-3441, ~3918, ~3976);
- `getViewerRoIAndTexture` (~3622, ~3664);
- the frame submit and handoff around ~4427-4557 and ~5253.

`invalidateUiContext` (~557) nulls the pointer under `gpuPlacementUiContextMutex`, but readers never take that mutex. The same race exists in the GUI when a viewer is closed during playback (`Gui/ViewerTab10.cpp` ~683). The scheduler also seems to admit frames after `stopPlayback()` returns; this milestone finds out why.

## Scope

**In:**
- Every off-main-thread read of `_imp->uiContext` goes through one snapshot taken under its mutex. A null snapshot bails out of the frame cleanly.
- A lifetime guarantee: the `OpenGLViewerI` a snapshot points at outlives every use of the snapshot. It is not enough to read the pointer once, because in the GUI the ViewerGL is deleted after `invalidateUiContext`.
- The test TearDowns (`SchedulerAbortLatency`, `Tests/Native/ViewerDeviceRoot_Test.cpp` ~497, `Tests/Scene/ViewerScene_Test.cpp` ~218) stop the viewer's engine before invalidating its UI context.
- The scheduler stops admitting playback frames once playback is stopped.

**Out:**
- Main-thread-only uses of `uiContext` (`setUiContext`, `redraw`, `removeGUI` paths), which already run on the thread that invalidates.
- Changing playback admission or prefetch policy beyond "no admission after stop".

**Edge cases:**
- **Viewer closed during playback:** the in-flight frame is dropped, not presented, and playback of that viewer ends without a crash or a modal error.
- **Viewer closed during a current-frame (non-playback) render:** same.
- **UI context invalidated between a frame's prepare and its present:** present sees the snapshot gone and drops the frame.
- **Main-thread requests from the scheduler** (such as the scheduler waiting on the main thread while holding the snapshot) must not deadlock against `invalidateUiContext` on the main thread.

**Assumptions:**
- In the GUI, `ViewerTab`'s destructor is the only place that invalidates while the widget can still be deleted right after. P1.T1 confirms this.

## Phase 666.1: Design the lifetime

- [ ] M666.P1.T1 — Map every off-main-thread uiContext use and choose the lifetime guard
  - files: read-only: `Engine/ViewerInstance.cpp`, `Engine/ViewerInstancePrivate.h`, `Engine/OutputSchedulerThread.cpp`, `Gui/ViewerTab10.cpp`, `Gui/ViewerGL*.cpp`; this file's `## Decisions`
  - approach: List each `_imp->uiContext` dereference reachable from the scheduler thread, the render pool or the handoff readback, with the function it is in, its line, and whether it can block on the main thread at that point (main-thread requests, `makeOpenGLcontextCurrent`, the handoff). Then pick one guard, and record the choice with its rationale in `## Decisions`:
    - (a) A lease. The scheduler path takes a shared lock (or a counted lease) on the UI context for the stretch where it uses the snapshot. `invalidateUiContext` nulls the pointer, then waits, exclusively, for open leases. This is valid only if no leased stretch waits on the main thread.
    - (b) Main-thread draining. `invalidateUiContext` first aborts the viewer's playback and current-frame renders, and pumps events until the scheduler has released the viewer, as the test's `stopPlayback` (~519) does. Only then does it null the pointer.
  - verify: `## Decisions` holds the dereference list with file:line and the chosen guard, with the deadlock argument.
  - size: M

## Phase 666.2: Fix

- [ ] M666.P2.T1 — Read uiContext once under its mutex into a guarded snapshot passed down the prepare path
  - files: `Engine/ViewerInstance.cpp`, `Engine/ViewerInstance.h`, `Engine/ViewerInstancePrivate.h`, `Tests/SchedulerAbortLatency_Test.cpp`
  - approach: Implement P1.T1's guard:
    - take the snapshot at the entry of `preparePlaybackFrame` and of the current-frame render entry, under `gpuPlacementUiContextMutex`;
    - pass the `OpenGLViewerI*` down as a parameter through `getRenderViewerArgsAndCheckCache`, `getViewerRoIAndTexture`, `submitViewerFrameToRenderScheduler` and the handoff;
    - bail with the existing failed-frame path (`frame->failed = true; finishPlaybackFrame`) on null;
    - remove the direct `_imp->uiContext->` reads off the main thread.
    Add a test that invalidates the UI context from the main thread in a loop while playback prepares frames (the slow effect from the fixture). It passes with no crash and no presented frame after the invalidate, using the counting registry.
  - verify: ctest SchedulerAbortLatency passes with the new test, and with `--gtest_repeat=200` under CPU load (`stress-ng` or a parallel ctest -j) there are 0 crashes. A grep shows no `_imp->uiContext->` left on scheduler paths.
  - size: L
- [ ] M666.P2.T2 — Stop the engine before invalidating the UI context in the viewer test teardowns
  - files: `Tests/SchedulerAbortLatency_Test.cpp` (`TearDown` ~457), `Tests/Native/ViewerDeviceRoot_Test.cpp` (~497), `Tests/Scene/ViewerScene_Test.cpp` (~218)
  - approach: In each TearDown, abort and wait for the viewer's render engine (`abortRenderingNoRestart`, then pump until `!isDoingSequentialRender()`, the fixture's `stopPlayback` helper) and quit it, before `invalidateUiContext()`. Then reset the project.
  - verify: ctest SchedulerAbortLatency, ViewerDeviceRoot and ViewerScene pass with `--gtest_repeat=100` under load, with no crash.
  - size: M
- [ ] M666.P2.T3 — Admit no playback frame after stopPlayback returns
  - files: `Engine/OutputSchedulerThread.cpp` (~2727 and the admission loop around it), `Tests/SchedulerAbortLatency_Test.cpp`
  - approach: Find why a frame can still be prepared after the abort, once `isDoingSequentialRender()` is false. Check the order of the "running" flag clear against the admission check, and look for an already-queued admit that does not re-check abort. Make abort and stop close admission before the sequential-render flag drops. Record the cause in `## Decisions`. Add a test that counts `preparePlaybackFrame` calls after `stopPlayback()` returns, through the fixture's probe, and expects 0.
  - verify: The new test passes with `--gtest_repeat=200` under load, and the `ViewerPlayback*` tests in SchedulerAbortLatency still pass.
  - size: M

## Phase 666.3: GUI check

- [ ] M666.P3.T1 — Close a viewer during playback under Xvfb
  - files: `Tests/gui/m666_viewer_close_during_playback.py` (new)
  - approach: Build Read → slow effect (e.g. a heavy Blur at UHD) → Viewer, start playback, close the viewer's tab (and, in a second case, delete the Viewer node) mid-frame, repeated 20 times, then open a new viewer and play. The script checks that Natron is still alive, that no error dialog appeared, and that the new viewer plays frames.
  - verify: the script passes under Xvfb (`Tests/gui/run-gui-test.sh`) on the milestone build.
  - size: M

**Verification gate:** ctest SchedulerAbortLatency (with `--gtest_repeat=200` under load), ViewerDeviceRoot and ViewerScene pass with no crash; GUI script `Tests/gui/m666_viewer_close_during_playback.py` passes under Xvfb.

## Decisions

- 2026-12-05 (P1.T1, natron-executor-4, opus implementer): M708 - Viewer Renders Without UI Context (5b7ff9bf23) already routes every off-main-thread `uiContext` use through `withUiContext()` under `uiContextMutex`. That covers `readGpuPlacementUiState`, `getGpuPlacementRoI`, `setupMinimalUpdateViewerParams`, `getViewerRoIAndTexture`, `getRenderViewerArgsAndCheckCache`, `completeViewerRender` (which fetches only the handoff preparer) and the getters. Guard (a) is therefore in place: each lease is one short getter that never waits on the main thread, and `writeUiContext(NULL)` takes the mutex with the GIL released. Passing one snapshot down the prepare path would hold the lock across renders and break that argument, so P2.T1 adds no engine change, only the looping-clear test `ViewerPlaybackSurvivesItsUiContextClearedInALoop`. `ViewerTab::~ViewerTab` is the only GUI caller of `invalidateUiContext`.
- 2026-12-05 (P2.T3 cause): `RenderEngine::renderCurrentFrameInternal` restarted playback whenever the scheduler still read as working (`working || autoRestart`). A current-frame request handled during a stop queued a restart that the thread took after `stopPlayback` returned. `abortRenderingNoRestart` also cleared auto-restart only when it found something to abort. The fix continues playback only when auto-restart is on and clears auto-restart first, unconditionally. Behaviour change: a request that arrives while playback is stopping, or after a play-once run, renders the current frame instead of restarting playback. Test: `ViewerPlaybackPreparesNoFrameOnceStopped`. Code 89f8371cd8; gate m666-g1 run 47592884865.
- 2026-12-06 (review round 1, PR #582, Claude opus): 0 major, 5 minor and 2 nit findings, all fixed in 57c1d08ea6. A new recursive `playbackRestartMutex` covers both the auto-restart check plus restart queueing in `renderCurrentFrameInternal` and the clear plus `dropPendingTasks` plus abort in `abortRenderingNoRestart`, so a stop from another thread (`notifyRenderFailure`) can no longer let a restart in. Nothing taken under the lock waits on a condition, the main thread or the scheduler thread. A playback still running with auto-restart off is now aborted, with no restart, before a current-frame render. The alternative, re-enabling auto-restart when a playback task starts, was rejected because it would bring the restart-after-stop bug back. Pressing play still queues outside the lock (`renderFrameRange` moves the timeline); the abort-when-off rule covers that window. New test: `ViewerPlaybackStopOffTheMainThreadDropsARacingRestart`. The fake UI now counts calls made while detached. The GUI script checks that each closed viewer was playing, and adds a close during a single-frame render.
- 2026-12-06 (natron-executor-4): `m600_viewer_playback` timing is not an M666 regression. With GUI-only reruns on the same base 5dede733f9, plain main averaged 55, 79 and 53 ms per frame and M666 averaged 81, 46, 71 and 72 ms. The ranges overlap, so the variation is runner noise. The script also misses its 46 ms budget on main, which M626 - Native Geometry Viewer Bench And Checks owns. An opus static check found no M666 path on that playback.
- 2026-12-06 (shipped, natron-executor-4): PR CI run 47633605258 passed after rerunning its failed job; the first attempt failed only `ProgressiveRenderTest.AMoonRaySessionThatStopsAnsweringIsMadeAgainOnceThenFails`, a MoonRay first-frame stall that M666 does not touch (M810/M678 territory). PR #582 squash-merged into main as bc9543f5fb.
