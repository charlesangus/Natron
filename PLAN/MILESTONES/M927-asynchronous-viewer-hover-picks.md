# M927 - Asynchronous Viewer Hover Picks

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time (user, 2026-12-18: stubbed in the inbox drain; the claiming PM elaborates it before its first task).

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

## Decisions

- 2026-12-16 — (user) Asynchronous hover picks are their own milestone, separate from M363 - Geometry Display Extras.
- 2026-12-31 — (user) Start now despite the overlap with M679 - Viewer Budget Orbit Performance in the pick path (`pickMustWait`, `SceneViewportRenderer::pick`, `Gui/SceneHover.h`): whichever of the two finishes second rebases and resolves the conflicts.
