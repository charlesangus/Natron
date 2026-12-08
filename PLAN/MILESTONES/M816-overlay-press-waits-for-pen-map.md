# M816 - Overlay Press Waits For Pen Map

A press on a mapped overlay must not be refused just because the pen map is still being prepared. `ViewerTabPrivate::mapPenThroughChain` (`Gui/ViewerTab20.cpp` ~382-405 in the source note; the function sits near ~319-438 on `feature/f25-overlay-flow`) refuses a press when the prepared map for the chain's current state (for example SplineWarp) isn't ready. The press then falls through to the viewer's rectangle selection, clears the Roto selection and the drag does nothing. It was seen once in `Tests/gui/m435_overlays_through_warps.py`'s roto-splinewarp case (run 47540314362), passing on re-run, and users hit it too when pressing quickly after a change. This milestone holds the press (or prepares the map for it) instead. It follows M435 - Overlays Deform Through Warps and is a member of F25 - Overlay Flow.

## Scope

**In:**
- Handling a press, and its following drag and release, while the pen map for the current chain state is pending.
- The GUI script waiting for the pen map as well as the drawing.

**Out:**
- Making the map itself faster or scheduled earlier (M814 - Overlay Jobs Before Renders).
- Presses on unmapped overlays (no chain): unchanged.

**Edge cases:**
- The held press must not freeze the event loop: a bounded wait or a deferred replay, never a blocking spin on the GUI thread.
- If the map never arrives (abort, error, chain changed again) the press is released to the old behaviour or dropped after the bound, with no stuck state; a second press, a key press or a release cancels a held one.
- The replayed press uses its original position and modifiers; the drag that followed during the hold is replayed in order or collapsed to its latest position.
- A state change during the hold (another knob edit) makes the held press wait for the new map, within the bound.
- Several overlays (Roto, Transform, Tracker) in the chain: only the pressed overlay's map matters.

**Assumptions:**
- Unconfirmed: whether deferred replay or synchronous preparation of the map for the press is better. Synchronous preparation can take seconds through a heavy warp, so deferred replay is the default; the first task decides and records it.

## Phase 816.1: Hold the press

- [x] M816.P1.T1 — Read the press path and record the hold design
  - files: `Gui/ViewerTab20.cpp` (`mapPenThroughChain`, its caller ~257), `Gui/ViewerTabPrivate.h` (~327), `Engine/OverlayPointMap.{h,cpp}` (readiness query and completion signal)
  - approach: find how readiness is known and what signals completion; choose deferred replay (preferred) or bounded synchronous preparation, set the bound, and add a `## Decisions` entry here.
  - verify: the Decision names the mechanism, the bound and the cancel conditions.
  - size: M

- [x] M816.P1.T2 — Hold and replay the press
  - files: `Gui/ViewerTab20.cpp`, `Gui/ViewerTabPrivate.h`, `Gui/ViewerGL.cpp` if press events are routed there
  - approach: when the map is pending, store the press (position, button, modifiers), do not let it reach rectangle selection, and replay it on map completion or release it after the bound. Handle the edge cases in Scope.
  - verify: a headless or GUI-harness test presses during a pending map and asserts the Roto selection is not cleared and the replayed press starts the drag; a second case asserts the held press is released after the bound when the map never arrives.
  - size: L

## Phase 816.2: GUI script

- [x] M816.P2.T1 — Make the GUI test wait for the pen map and cover a quick press
  - files: `Tests/gui/m435_overlays_through_warps.py`
  - approach: after each state change wait for the pen map's ready signal as well as the drawing; add a case that presses immediately after a change and checks the drag moves the point. Script 2D knobs with `.set(x, y)`.
  - verify: the script passes on the remote gate; the immediate-press case fails with the P1.T2 change reverted.
  - size: M

**Verification gate:** the P1.T2 tests, `m435_overlays_through_warps.py` green across three consecutive remote GUI runs, and a check under Xvfb that the viewer stays responsive while a press is held.

## Decisions
- 2026-12-07 — P1.T1 hold design (opus consultant): deferred replay. When `mapPenThroughChain` finds the pressed overlay's pen chain pending (no prepared forward/inverse, or pending legs at press time), `ViewerTabPrivate` holds the press (position, zoom, pen type, pressure, buttons, modifiers, time/view, node) and queues the following motions and release in order (cap 1024, oldest merged); ViewerGL enters a held mouse state so nothing reaches rectangle selection. Re-check on a 20 ms single-shot timer while a hold exists and on the leg nodes' `overlayMapChanged`; each re-check re-resolves the current state, so an edit during the hold waits for the new map within the original deadline. Bound 3000 ms from the press (named constant); on expiry the gesture is dropped (input swallowed until release), never handed to rectangle selection, so the Roto selection survives. Cancel: a key press or a second press drops the hold and is handled normally; node gone or time/view change drops it. Departure from the edge-case list: a release does not cancel a held press, it ends the queue and the whole press-motions-release gesture is replayed, because a quick press-drag-release (and the GUI harness's synchronous gestures) would otherwise never work. Testable core in pure `Gui/HeldOverlayPress.{h,cpp}` with injected time (pattern of `Gui/ViewerStaleCueTiming.h`); `PyViewer.isOverlayPenMapReady()` and `PyViewer.hasHeldOverlayPress()` for the GUI script. Same refusal in `mapPenThroughSurface` (3D surface overlays) left out of scope.
- 2026-12-07 — P1.T2 (d8ddb91e9a) details: modifier keys (Shift, Ctrl, Alt, Meta, AltGr) and auto-repeats do not cancel a hold, so a modifier pressed just after the press does not kill a modified drag; any other key drops it and, like the deadline, swallows input until the release. `PyViewer.isOverlayPenMapReady()` starts background preparation for a chain that is not ready (skipped if one is queued) so a polling script cannot wait forever. Known limit: an overlay whose map never becomes ready holds every viewer press for 3 s and then drops it, so rectangle selection is unavailable over it until the map lands.
- 2026-12-07 — **A quick press after a state change is usually not held (PM, from GUI run 47943530048).** The press is mapped through the map last built for the same chain, frame and view when the current-state map is pending (the deliberate one-event lag), so it is held only when no map exists at all. `PyViewer.getLastOverlayPressPath()` reports none/direct/current/earlier/held; the m435 check accepts held, earlier or current when the current map was not ready. The GUI script therefore does not exercise a real hold; hold and replay are covered by HeldOverlayPress_Test.
- 2026-12-07 — P1.T2 and P2.T1 done at 6c3a635c4d; gate run 47959656541 green (m435 118/118), two GUI-only reruns queued.
- 2026-12-08 — Done: PR #621 merged into F25 as 838dce4d03. Review: 9 findings, all fixed (deadline hands the press to the overlays below; forced-hold GUI case). Gate 47973530267 green, m435 green 3× (129/129), PR CI 47981412324 green. Xvfb responsiveness check not run (no Docker in the session).
