# M927 - Asynchronous Viewer Hover Picks

The user decided on 2026-12-16 to make this a separate milestone, not part of M363 - Geometry Display Extras (change-request, refs M363).

`SceneViewport::pickHover` → `pickPrimAt` → `runWithEngineContext` → `callOnRenderThread` blocks the GUI thread while `UsdImagingGLEngine::TestIntersection` renders the whole scene. On million-element scenes the M363 gate measured 150-300 ms main-thread gaps, with about 176 ms blocked on the render thread. `SceneHoverThrottle` in `Gui/SceneHover.h` accepts long picks by design, which conflicts with the rule that the UI never stalls. This milestone posts hover picks to the render thread (`postToRenderThread`) and delivers results through `postToView`, so the GUI never waits.

Acceptance sketch:
- Hovering over a million-element scene never blocks the GUI thread on a pick.
- The M363 million-element windows, run with hovering, stay within 100 ms.

## Scope

**In:**
- Posting hover picks with `postToRenderThread` and returning results with `postToView`.
- A snapshot of the GUI-owned state `SceneViewportRenderer::pick` reads: frustum and camera, guides, volume and box picks, look-through.
- A defined order between a click that arrives while a hover pick is in flight and that pick.
- Dropping stale results when the pointer has moved.
- `SceneHoverThrottle` (`Gui/SceneHover.h`) no longer accepting long blocking picks.

## Phase 927.1: Prepared pick requests

- [x] M927.P1.T1 — Split `SceneViewportRenderer::pick` into a main-thread prepare and a render-thread pick of the snapshot
  - files: `Gui/SceneViewport.cpp` (`SceneViewportRenderer::pick` ~:11836, `computeFrustum` ~:3102, `renderParams` ~:3201, `pickVolume`/`pickBox`/`pickBudgetBox` ~:7274-7500, `currentGuides` ~:2752), `Gui/SceneViewport.h`, `Tests/SceneViewport_Test.cpp`
  - approach: add a `ScenePickRequest` struct holding x, y, w, h, the frustum, `renderParams()`, `showGuides`, `lookThrough` and the guides the pick tests against. Fill it in `preparePick(x, y, w, h, ScenePickRequest*)` on the main thread, under a try-shared `stageMutex` lock as M679's `preparePickWarm` does, and return false (busy) when the lock is not free. Add `pickPrepared(const ScenePickRequest&, bool* busy)`, which runs on the render thread and reads only the request plus state the render thread owns (drawn box lists, the progressive frame, the engine). Its locking and `StormGLSection` handling match today's `pick`. The guides are either a copy or a `shared_ptr<const vector>`, whichever keeps `currentGuides()`'s lazy cache single-writer. Keep `pick(x, y, w, h, busy)` as prepare plus `pickPrepared`, so existing callers and tests are unchanged. `pickPrimAt` (~:22649) calls prepare, then `runWithEngineContext(pickPrepared)`. The Storm and progressive branches both take the request.
  - verify: gtest `SceneViewportStorm.*Pick*` still passes. A new `SceneViewportStorm.APreparedPickKeepsTheViewItWasPreparedFor` prepares at a pixel over /World/Box, calls `setFreeCamera` to move the camera off it, and `pickPrepared` still returns /World/Box.
  - size: L
- [x] M927.P1.T2 — The same prepare/pick split for `pickComponents`
  - files: `Gui/SceneViewport.cpp` (`SceneViewportRenderer::pickComponents` ~:12201), `Gui/SceneViewport.h`, `Tests/SceneViewport_Test.cpp`
  - approach: reuse `ScenePickRequest` with a rect, the component type and the nearest flag. `pickComponents(...)` stays as a wrapper. `pickComponentsAt` (~:23322) and `pickComponentsIn` (~:23387) prepare on the main thread, then run the prepared pick through `runWithEngineContext`.
  - verify: gtest `SceneViewportStorm.*Component*` and `SceneEditGeoTargetTest.*` pass. A new `SceneViewportStorm.APreparedComponentPickKeepsItsView` works like P1.T1's test.
  - size: M

## Phase 927.2: Asynchronous hover

- [x] M927.P2.T1 — `SceneHoverThrottle` tracks one pick in flight and tells a stale result from a current one
  - files: `Gui/SceneHover.h`/`.cpp` (class ~:81, impl ~:165), `Tests/SceneHover_Test.cpp`
  - approach: add `sent(now)`, which returns a ticket (a generation number) and marks a pick in flight. `moved()` to a new position, `suspend()`, `left()` and `invalidate()` each bump the generation. `arrived(ticket, now, costMs)` returns whether the result is still current, clears the in-flight mark either way, and on a stale result leaves the pick owed. `due()` is false while a pick is in flight. Cost-based stretching stays only to pace render-thread load (at most 2x cost, capped at 1 s); it no longer bounds a GUI stall. Rewrite the class doc to say picks never block. Append only: leave M679's `ScenePickPassState` and `scenePickPassAction` to rebase beside it.
  - verify: the existing gtest `SceneHoverThrottle.*` cases pass, plus new `SceneHoverThrottle.OnlyOnePickIsInFlight`, `SceneHoverThrottle.AResultForAPositionLeftIsStale`, `SceneHoverThrottle.InvalidatingOrSuspendingMakesTheInFlightPickStale` and `SceneHoverThrottle.AStaleResultLeavesThePickOwed`.
  - size: M
- [x] M927.P2.T2 — `pickHover` posts object-mode picks to the render thread and applies the result through `postToView`
  - files: `Gui/SceneViewport.cpp` (`pickHover` ~:29156, `Implementation` busy helpers ~:17999-18010, `postToRenderThread` ~:18078, `postToView` ~:16935, `publishState` ~:22104, frame holds), `Gui/SceneViewport.h`, `Tests/SceneGizmo_Test.cpp`
  - approach: with a render thread and `!pickMustWait()`, prepare a request (P1.T1), call `hoverThrottle.sent()`, set `hoverPickRunning`, then `postToRenderThread`. The posted job runs `pickPrepared` and hands back the path, the busy flag and the ticket via `postToView` to `onHoverPicked`. `onHoverPicked` clears the flag, calls `arrived()`, applies `setHoverHighlight`/`natronSceneHover` only when current and no button is down, reschedules when busy or stale, then runs `onFrameHoldCleared()` so deferred clicks go next. Add `hoverPickRunning` to `renderThreadBusyBesideFrames()` and the `renderThreadBusy` frame hold, as M679 does for `pickWarmRunning`. Without a render thread (`usesRenderThread` false) the pick stays synchronous, because that engine belongs to the widget. Publish `natronSceneHoverPickWaits`, the count of hover picks the GUI waited for, which must stay 0 when `natronSceneRenderThread` is set. Add a test hook, `setHoverPickRunnerForTests(std::function<void(std::function<void()>)>)`. It takes the posted job in place of the render loop, even without GL, and the job calls `pickPrimOverride`.
  - verify: a new gtest fixture `SceneHoverAsyncTest` in `Tests/SceneGizmo_Test.cpp`, built like `SceneEditTargetTest` (~:1450) with the override and the runner hook. `PickHoverReturnsBeforeThePickRuns`: after a move and the hover timer, one job is held and `natronSceneHover` is unchanged. `TheResultShowsOnceTheJobRuns`. `AResultForAPositionLeftIsDropped`: a move before the job runs gives no stale text and a second job. `natronSceneHoverPickWaits` stays 0.
  - size: L
- [x] M927.P2.T3 — A click during an in-flight hover pick is deferred until that pick returns, then runs first
  - files: `Gui/SceneViewport.cpp` (`pickPrimAt` ~:22649, `pickPrimsIn` ~:22680, `pickComponentsAt` ~:23322, press ~:27869, `serviceDeferredInput` ~:20600-20712, double-click ~:28196, `clearHover` ~:29139), `Tests/SceneGizmo_Test.cpp`
  - approach: a press while `hoverPickRunning` defers its pick (busy, `pressOwedPick`) and does not queue behind the hover job. The press also suspends hover, so the hover result is dropped when it arrives. `onHoverPicked` then services the deferred press, so the click picks what is under it now. Check `hoverPickRunning` before the test overrides in all three pick functions, so tests see the same order. Double-click reads the deferred press's `pressPrim`, so it needs no extra path.
  - verify: gtest `SceneHoverAsyncTest.AClickDuringAHoverPickWaitsForItThenSelects`: while a hover job is held, a click leaves `hasDeferredInput()` true and the selection unchanged. After the job runs, the click selects the override's prim and `natronSceneHover` stays empty. `SceneHoverAsyncTest.ADoubleClickDuringAHoverPickTargetsThePrim`. `SceneEditTargetTest.*` passes.
  - size: M

## Phase 927.3: Component hover and the gate windows

- [x] M927.P3.T1 — Component hover posts its pickComponents passes and maps the hits on the main thread
  - files: `Gui/SceneViewport.cpp` (`pickHover` components branch, `pickComponentsAt` ~:23322), `Tests/SceneGizmo_Test.cpp`
  - approach: mirror P2.T2 for `componentsPickable()`. The job runs the prepared face or edge passes (P1.T2) in one go, including the fallback passes `pickComponentsAt` now chains. `onHoverPicked` runs `mapComponentHits`, `componentsOfPickedFaces`, `pickedPackedUsdPrimitives` and `sceneHoverShape` on the main thread. Points mode (`pointsProjectedIn`) uses no render thread and is left as is.
  - verify: gtest `SceneHoverAsyncTest.ComponentHoverReturnsBeforeThePickRuns` (uses `pickComponentsOverride`). GUI `Tests/gui/m361_geo_pick.py`: its hover checks in every mode pass.
  - size: M
- [x] M927.P3.T2 — The hover GUI scripts check that the GUI never waited on a hover pick
  - files: `Tests/gui/m361_geo_pick.py` (`hover_mode` ~:251), `Tests/gui/m803_native_hover_bounds.py`
  - approach: around each hover-only phase, when `natronSceneRenderThread` is true, check that `natronSceneHoverPickWaits` did not rise. Keep the `PICK_TIMEOUT_S` polls, since results now arrive later.
  - verify: both scripts pass under `.local/tmp/tools/gui-local.sh <wt> Tests/gui/<name>.py` against the gate AppImage.
  - size: M
- [x] M927.P3.T3 — The M363 million-element windows hover again
  - files: `Tests/gui/m363_template_display.py` (~:496), `Tests/gui/m363_visualisers.py` (~:624)
  - approach: remove the "hover pick is synchronous" comments. Inside each stall window, send a `MouseMove` sweep across the view, about every 30 ms, then a `Leave`. Check that `natronSceneHoverPickWaits` is unchanged, and keep the existing `STALL_LIMIT_MS` and StallMonitor checks. These are runner GUI checks, not GPU-host timing lines.
  - verify: both scripts pass in the remote gate. Locally, the `natronSceneHoverPickWaits` check passes.
  - size: M

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/m361_geo_pick.py Tests/gui/m803_native_hover_bounds.py Tests/gui/m626_geo_viewer_features.py Tests/gui/m363_template_display.py Tests/gui/m363_visualisers.py Tests/gui/m802_served_volume_pick.py Tests/gui/scene_draw_pick.py Tests/gui/m1164_double_click_target.py"` is green, and ctest is green including `SceneHoverThrottle.*`, `SceneHoverAsyncTest.*`, `SceneViewportStorm.*Pick*`, `SceneViewportStorm.*Component*`, `SceneEditTargetTest.*` and `SceneEditGeoTargetTest.*`; then PR CI is green.

## Decisions

- 2026-12-16 — (user) Asynchronous hover picks are their own milestone, separate from M363 - Geometry Display Extras.
- 2026-12-31 — (user) Start now despite the overlap with M679 - Viewer Budget Orbit Performance in the pick path (`pickMustWait`, `SceneViewportRenderer::pick`, `Gui/SceneHover.h`): whichever of the two finishes second rebases and resolves the conflicts.
- 2026-12-31 — Points-mode component hover (`pointsProjectedIn`, main thread, no render pass) and the no-render-thread fallback stay synchronous: neither waits on a render thread.
- 2026-12-31 — Phase 927.1 landed as 0fec1c6dec on milestone/m927-asynchronous-viewer-hover-picks (uncompiled; first compile in gate 1). No existing test matched `SceneViewportStorm.*Component*`; the new `APreparedComponentPickKeepsItsView` is the direct coverage.
- 2026-12-31 — Phase 927.2 landed as c4d9bd8954. Deviations: a hover result is also dropped when camera, look-through or view size changed in flight; `pickComponentsIn` defers behind an in-flight hover pick too; a busy posted pick is re-owed via `invalidate(now)`. Gate 1 (run 53066357797, phase 1 only) cancelled as superseded.
- 2026-12-31 — Phase 927.3 landed as af949e7b00. Component hover runs every fallback pass of its mode in one render-thread job (up to 3 for edges), since only the main-thread mapping knows which are needed: render-thread cost, not GUI time. Gate 2 (run 53067670448, phases 1-2) cancelled as superseded.
- 2026-12-31 — Gate 3 (run 53068786340, af949e7b00): ctest 1937/1937, 7/9 GUI. m1164_double_click_target failed: a click deferred behind a returning hover pick waited a whole frame (`onFrameHoldCleared` ran before `serviceDeferredInput`) and the script read the selection before deferred clicks drained; fixed in 419e4b660d, passes locally. scene_armed_pick fails identically without M927 (Scene Graph panel hidden, never docked): dropped from the gate, info filed for M1191 - Gate Flakes Round 6.
- 2027-01-01 — Gate 4 green on 419e4b660d (ctest 1937/1937, GUI 8/8). PR #941 review round 1 (Claude; Codex exec failing): 2 medium, 5 low, all fixed in b09d209f3a. The paint hold stays (it keeps the displayed frame; dropping it would stall the GUI thread on the compose), but hover picks now wait for a pending finished frame to show, get a turn between back-to-back frames (they were starved), and back off when busy. New properties `natronSceneHoverPicksPosted`/`Applied`/`LongestMs`; the GUI checks assert picks were posted.
- 2027-01-01 — Gate 5 green on b09d209f3a (ctest 1937/1937, GUI 8/8; M363 windows posted 6-19 hover picks each, 0 waited on, longest 174 ms). Review round 2 on the fix commit: 3 low, fixed in 3f36d3bc03 (owed turn waits for a pending stage sync; back-off resets on leave/suspend; wait counter counts only calls queued behind a running hover job). Review closed; gate 6 on 3f36d3bc03.

- 2027-01-01: PR #941 squash-merged into feature/f59-3d-viewer-interaction-follow-ups as 9d588196cd after PR CI 53108478261 green on 7264cf600c.
