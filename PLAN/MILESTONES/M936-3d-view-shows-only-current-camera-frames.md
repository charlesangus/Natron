# M936 - 3D View Shows Only Current-Camera Frames

Size M. Deps: none.

Open question: Should the grey stand-in boxes also appear while a frame is pending when Scene Stand-In Mode is Off (so Off no longer means "the last frame stays up")? Recommended: no. Off means no boxes, and a pending frame shows the background colour with the grid, guides and handles at the current camera; the cost is that Off users see a bare view during a slow frame, where today they see a wrong one.

Found in the PR #671 review of M845 - GPU Clone And Smear Brushes (change-request, 2026-12-15, natron-executor-3). It predates M845 (same on `ship/f11-texture-painting`).

While a frame for a new camera or viewport size is pending, the Storm view keeps the previous frame, stretches it to the current viewport (`presentRenderTarget`, `Gui/SceneViewport.cpp`, about `:14002`) and draws current-camera overlays on top. That is a display-only transform of stale data, against "the viewer shows data exactly". The goal: a frame placed for another camera or size is never shown as the scene. While the real frame is pending the view shows a fast stand-in at the current camera, clearly a stand-in, then swaps to the real frame when it lands.

## Scope

**In:**
- When the front frame's `view` differs from `paintedView(w, h)` (camera, size or display change), the view no longer presents it. It shows the stand-in at the current camera instead, then the real frame once one for this view is ready.
- The stand-in is the existing wireframe-box stand-in (see "What the viewer already draws" below), drawn whenever a frame is pending, not only when the During Interaction latch has fired.
- A short grace before the stand-in appears when frames are cheap, so continuous tumbling of a light scene does not flash boxes on every frame.
- Fast cancel: a pending or running frame for an old camera is dropped the moment the camera moves again, and the stand-in draws no more than a paint.
- Preference text for Scene Stand-In Mode, the tooltips and the user docs.
- A GUI check and screenshots.

**Out:**
- Any display-only transform of an old frame: stretching, reprojecting, shifting or blending it. The viewer shows data exactly.
- Making the box stand-in look like the render. It is grey wireframe on a cleared view and stays that way, so it is never taken for the render.
- Non-Storm delegates' progressive frames (`renderRefinementIfIdle`): they already clear and refine at the painted view, with no frame kept from another view. Confirmed in M936.P1.T1 and left alone if so.
- A new raster or shaded preview. See the options below.

**Edge cases:**
- Continuous tumble or resize produces a new camera on every paint: the grace and the latch decide, and the view never alternates frame, boxes, frame.
- Resize: the widget's framebuffer is reallocated and holds nothing, so the stand-in shows at once, with no grace.
- Stand-in boxes not measured yet (first view after load, or a stage edit): the view shows the cleared background with the overlays, and the boxes join when the worker publishes; no stale frame in between.
- A stage with no boxable rows: cleared background with overlays.
- A frame that was running when the camera moved finishes for the old view: it is dropped, never shown (as the Scene Stand-In Mode tooltip already says for a frame mid-move).
- Overlays: the grid, guides and handles are always drawn at the current camera, as now.

**Assumptions:**
- The stand-in latch, box worker and `drawStandInBoxes` are correct and tested (M336 - Heavy Scene Acceptance; `Tests/gui/m336_stand_in.py`).
- Qt keeps the widget's framebuffer contents between paints that draw nothing, so the grace can leave the last composed image up for a few milliseconds (checked in M936.P2.T1; if it does not hold, the grace is dropped and the stand-in shows at once).

## What the viewer already draws

Found in `origin/main`:
- `SceneViewport::Implementation::presentRenderTarget` blits `frontFrame` (the Storm frame the render thread finished) into the widget, stretching it when the size differs and dropping its depth unless `frontFrame->view == paintedView(w, h)`. This is the behaviour to remove.
- `SceneViewport::paintGL` (about `:19300-19530`) already has `standInShown`: the view is cleared to the background and `renderer.drawOverlays(fbo, w, h, standInShown)` draws the stand-in boxes (`drawStandInBoxes`, grey, `:6261`) before the grid, guides, BBox rows and handles. `natronSceneStandIn` and `natronSceneStandInBoxes` publish the state for scripts.
- The boxes come from `SceneDrawBoxes` (`Gui/SceneDrawBoxes.{h,cpp}`), a worker that measures world bounds with `UsdGeomBBoxCache` and `extentsHint`, so an unloaded payload still has a box; rows still to be measured show as markers. They are drawn as instanced boxes in one call, however many there are.
- `updateStandInLatch`, `standInWanted`, `standInHoldsFrames` and `viewMoving` decide when the stand-in is up: only under During Interaction when the last full frame cost more than the Scene Stand-In Budget while the view moves, or under Always. Mode Off, and any under-budget move, keep showing the old frame stretched. That is the gap.
- Preferences: Scene Stand-In Mode (Off, During Interaction, Always), Budget, Boxes (Per Model, Per Draw State Row) and Refill Delay (`Engine/Settings.cpp:1595-1650`).
- No GL raster of the scene is drawn by the viewer itself apart from Storm; there is no proxy-purpose or template wireframe path in `Gui/SceneViewport.cpp`. Storm does have a wireframe draw mode (`UsdImagingGLDrawMode::DRAW_WIREFRAME`, `:2705`), but it runs through the same engine and render thread as the frame it would stand in for.

## Stand-in options

1. **Grey bounding boxes (existing stand-in), recommended.**
   - Pros: already built, tested and tuned (M336); drawn on the paint at the current camera, outside the render thread, so it costs one instanced draw per paint and never waits for the frame; exact bounds, never mistaken for a render; works for unloaded payloads; cancel is free because nothing renders for it.
   - Cons: no shape, only bounds; empty until the worker has measured, and a heavy stage edit restarts the measuring; a scene of one huge model is one box.
2. **Storm wireframe or points repr through the engine.**
   - Pros: shows real silhouettes and edges.
   - Cons: costs scale with the geometry that made the full frame slow in the first place; it competes with the full frame for the render thread and the GPU, so a tumble would stutter the same way; needs the whole stage loaded, so it is useless for unloaded payloads; cancelling it is as hard as cancelling the frame. Rejected.
3. **Background and overlays only (the old option b).**
   - Pros: simplest and exact.
   - Cons: a slow frame shows an empty view, so orientation is lost. Kept as the fallback when no boxes exist and as what Off shows.
4. **The old frame at its own camera with a stale cue (the old option a).**
   - Cons: the view then shows a scene the camera is no longer at, and overlays would have to be drawn at the old camera too; it sets aside the user's answer ("standins until new frame is ready"). Rejected.
5. **A low-resolution render of the new camera.**
   - Cons: it is a second render path with its own cache, cancel and delegate-compat work, and a lower-resolution image can be read as the real render. Out of scope; revisit only if the boxes prove too coarse at UAT.

Recommendation: option 1, with option 3 as the fallback and for Off.

## Phase 936.1: No stale frame shown
- [ ] M936.P1.T1 — Pending-frame predicate and the policy in `paintGL`
  - files: `Gui/SceneViewport.cpp` (`Implementation::presentRenderTarget`, `paintedView`, `updateStandInLatch`, `standInShown` in `SceneViewport::paintGL`, `standInHoldsFrames`), `Gui/SceneViewportRenderer` call sites of `setStandIn` and `setFill`
  - approach:
    - Add `Implementation::framePending(w, h)`: true when `frontFrame` is null or `frontFrame->view != paintedView(w, h)`.
    - In the Storm render-thread branch, show `frontFrame` only when not pending. When pending and the mode is not Off, `standInShown` is true regardless of the latch; when Off, clear to the background and draw overlays (the `noteBlankPaint` / "clear" path), never the stale frame.
    - Remove the stretch from `presentRenderTarget`: it blits only a frame of the painted size and view, so the `sameSize` / `sameView` branching goes, and the depth blit is unconditional.
    - Keep `frontFrame` itself until the new one lands, since the pending test needs its view.
    - Confirm the non-Storm path (`renderRefinementIfIdle`) never presents a frame kept from another view; record the finding in the PR.
    - The new-frame swap stays all at once, as the Scene Stand-In Mode text already promises.
  - verify: a native or GUI check that with the front frame's view differing, `natronSceneStandIn` is true (modes Interaction and Always) or the view equals the cleared background (Off); no pixel of the old frame is shown; `presentRenderTarget` has no path that scales.
  - size: M
- [ ] M936.P1.T2 — Fast cancel of frames for a superseded view
  - files: `Gui/SceneViewport.cpp` (`frameStartOwed`, `runningFrameView` near `:14901`, `standInHoldsFrames`, `backgroundFrameRunning`), `Gui/SceneViewportRenderer.{h,cpp}` (`forgetBackgroundView`, the render loop's abort path)
  - approach:
    - When the painted view changes while a frame runs, abort it through the renderer's existing abort/invalidate path, and start the next frame only for the newest view (`runningFrameView` already tracks which one runs). Count a finished frame for a superseded view as dropped, never presented.
    - The stand-in draws no renderer work, so a continuous tumble cancels at paint rate.
  - verify: scripted orbit of a heavy scene (the M336 city): the frames presented all have `frontFrame->view == painted view`, and the time from the last camera move to the abort is below one paint (assert on a published counter, not wall time).
  - size: M

## Phase 936.2: No flash on cheap scenes
- [ ] M936.P2.T1 — Grace before the stand-in
  - files: `Gui/SceneViewport.cpp` (`paintGL` pending branch, `noteView`, `viewStillClock`, `noteFullFrame`), `Engine/Settings.{h,cpp}` only if a knob is needed
  - approach:
    - A frame pending for less than the last full frame's cost (`lastFullFrameMs`, capped at the Scene Stand-In Budget) leaves the widget as last composed: the paint draws nothing new, so no frame of another camera is presented or stretched and nothing flashes. After the grace, or at once on a resize, the stand-in shows.
    - Use `QTimer` the paint already arms (`frameStartFallback`) to repaint when the grace ends. Add no knob unless UAT shows the derived grace is wrong; if one is needed, name it Scene Stand-In Grace and put it beside the Refill Delay.
    - First confirm that the widget keeps its framebuffer across a paint that draws nothing; if not, drop the grace and show the stand-in at once (hysteresis through the existing `overBudget` latch then limits flashing).
  - verify: an orbit of a light scene (full frames under the budget) never shows `natronSceneStandIn` true on a still frame and publishes no more than one boxes-to-frame swap per camera stop; an orbit of the heavy city shows boxes continuously while moving, never frame-boxes-frame.
  - size: M
- [ ] M936.P2.T2 — Settings text and docs
  - files: `Engine/Settings.cpp` (`:1595-1650`, the Off and During Interaction entries and the mode tooltip), the user docs page for the 3D viewer's stand-in (find with `grep -rl "Stand-In" Documentation/`)
  - approach:
    - Off: no boxes; the view shows the background and overlays while a frame is pending. During Interaction and Always: the stand-in also shows while any frame for the current view is pending. Say plainly that the grey boxes are a stand-in, not the render. Do not name other applications.
  - verify: text read in Preferences; docs build has no broken reference.
  - size: S

## Phase 936.3: GUI checks and sign-off
- [ ] M936.P3.T1 — GUI script
  - files: `Tests/gui/m936_pending_frame_standin.py` (new, modelled on `Tests/gui/m336_stand_in.py`)
  - approach:
    - Use the heavy city graph of M336. Under Always, During Interaction (heavy) and Off, orbit and resize, and read `natronSceneStandIn`, `natronSceneStandInBoxes`, `natronSceneLastFullFrameMs` and the paint-note state.
    - Checks: while a frame is pending the view never equals the old frame (compare a grab to the one taken before the move, stretched or not); the stand-in shows at the current camera (box count above zero, overlay positions follow `natronSceneFreeCamera`); the real frame replaces it once; Off shows the cleared background, never boxes.
    - Screenshots: `pending-standin`, `pending-off`, `frame-landed`, one file each.
    - 2D knobs use `.set(x, y)`, never `setValue(a, b)`.
  - verify: passes under Xvfb through `Tests/gui/run-gui-test.sh`, and in the remote gate with `--gui Tests/gui/m936_pending_frame_standin.py`.
  - size: M
- [ ] M936.P3.T2 — Screenshots to the user
  - files: the screenshots from the GUI run in `$NATRON_GUI_TEST_OUT`
  - approach: Send each screenshot to the user as its own file (no contact sheets). The milestone is not checked off until the user approves them (UI task).
  - verify: user approval recorded under Decisions.
  - size: S

**Verification gate:** full ctest green; `Tests/gui/m936_pending_frame_standin.py` and `Tests/gui/m336_stand_in.py` pass under Xvfb; no path of `presentRenderTarget` scales a frame; screenshots shared and approved by the user.

## Decisions

- 2026-12-18 — User answer to "what to show while the new frame is pending": "Standins until new frame is ready possible?" Yes: the viewer already has a box stand-in, and this milestone uses it while any frame is pending (user).
- 2026-12-18 — The old frame is never stretched or shown at another camera; the stand-in is the existing grey wireframe boxes, kept visibly unlike the render (planner pick, from the stand-in options above). It replaces the old two-option question (stale frame with a cue, or background with a delay).
- 2026-12-18 — Fast cancel and "the viewer shows data exactly" both hold: the stand-in does no renderer work and applies no transform to any rendered frame (planner).
