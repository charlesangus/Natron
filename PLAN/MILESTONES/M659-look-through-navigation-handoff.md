# M659 - Look-Through Navigation Handoff

While looking through an unlocked camera or light, any tumble, pan, dolly or wheel move snaps the view back
to wherever the free camera was before the look-through. The free camera should take over the
look-through pose and move on from there, so the navigation is one smooth move (user, 2026-11-29).

Code (origin/main `Gui/SceneViewport.cpp`, 2026-11-29):
- `SceneViewportRenderer::tumble` (~5829), `pan` (~5862) and `dolly` (~5882) each start with
  `noteCameraMoved(); lookThrough.clear();` and then change the stale `freeCamera`.
- `SceneViewportRenderer::getViewPose` (~5673) already computes the looked-through prim's cameraToWorld,
  `viewHeight` and `pivotDepth`.
- `FreeCamera` (`Gui/SceneViewport.h`) holds pivot, distance, azimuth, elevation, fovY and viewMode.
- Locked navigation (`navigatesLockedCamera`, ~13232) writes the camera's knobs and is not affected.

## Scope

**In:**
- On the first navigation event while looking through with lock off, the free camera is set to the
  look-through pose before the delta is applied: eye, orientation, pivot at `pivotDepth` along the view
  axis, and field of view.
- The same for every look-through source: USD cameras, lights and any prim that `getViewPose` resolves.
- An orthographic camera hands off as an orthographic free view with a matching view height.

**Out:**
- Locked look-through navigation: unchanged.
- Leaving look-through by other means (the menu, picking another camera): unchanged.

**Edge cases:**
- Roll: the free camera has no roll. A rolled camera hands off with roll dropped, so expect one visible
  roll snap at the first move. Record the residual roll angle in the test.
- Z-up stages: decompose azimuth and elevation in the stage's up axis, as the free camera already does.
- `getViewPose` reports busy (the stage try-lock failed): skip the handoff and do not clear `lookThrough`
  for this event, so the next event retries.
- A tumble straight after the handoff orbits around the new pivot, not the old one.

## Phase 659.1: Handoff

- [x] M659.P1.T1 — Adopt the look-through pose into the free camera
  - files: `Gui/SceneViewport.cpp`, `Gui/SceneViewport.h`, `Tests/SceneViewportCamera_Test.cpp` (new, or
    the existing free-camera test if there is one; grep `FreeCamera` under `Tests/`)
  - approach: factor a pure function, `FreeCamera freeCameraFromPose(const GfMatrix4d& camToWorld, double
    pivotDepth, double viewHeight, bool ortho, double fovY, bool zUp)`. It computes eye = translation and
    back = +Z axis, pivot = eye − back × pivotDepth, distance = pivotDepth, azimuth and elevation from back
    in the up axis, and fovY or the ortho height. Add `SceneViewportRenderer::adoptLookThrough()`, which
    calls `getViewPose`, returns false when busy, and otherwise assigns `freeCamera`. Call it at the top of
    `tumble`, `pan` and `dolly`, before `lookThrough.clear()`, only when `lookThrough` is non-empty. Stop
    `tumble` forcing Perspective when the handoff produced an ortho view.
  - verify: a gtest on `freeCameraFromPose`, round-tripping it against the free camera's own
    view-matrix builder. For Y-up and Z-up, for perspective and ortho, and for several orientations, the
    rebuilt view matrix matches the input pose within 1e-6, roll excluded.
  - size: M

- [x] M659.P1.T2 — GUI check of a smooth handoff
  - files: `Tests/gui/scene_look_through_handoff.py` (new)
  - approach: under Xvfb, load a stage with a USDCamera aimed off-axis, look through it with lock off, grab
    the viewport, send a 1-pixel pan, and grab again. The two images must match within a small pixel
    offset, not a full view jump. Repeat for a tumble and a wheel step, and for a USDLight look-through.
    Fixtures live under `build/` (memory: GUI fixtures must live under build/).
  - verify: the script passes, and it fails when `adoptLookThrough` is stubbed out.
  - size: M

**Verification gate:** the build passes, and ctest `SceneViewportCamera` and the GUI scripts
`scene_look_through_handoff.py` plus the existing `scene_viewer_*` scripts pass under Xvfb.

## Decisions
- 2026-12-07 — Stage cameras only: the viewer has no light look-through (`getViewPose` resolves only UsdGeomCamera), so the USDLight case in T2 is dropped. Lights get the handoff automatically once they can be looked through.
- 2026-12-07 — Added an angled orthographic free-camera mode (`eViewModeOrthographic`, appended to the enum) so an off-axis ortho camera hands off at its own angle. It shows as "Free camera" with no view-mode menu entry yet.
- 2026-12-07 — Code 4af6aa83ac (unbuilt); gate1 launched.
- 2026-12-07 — The orthographic look-through aperture in the GUI test is in millimetres (6000 mm = 6 units at 1 m/unit); the viewer was correct. Review round 1: 9 fixed (stable azimuth near the poles, footprint pass bound), 1 deferred (busy-path test needs a private mutex). Gate5 run 47861071554 green: ctest 1323/1323, GUI 5/5. Merged into F44 - UI Polish Batch III as 38182ffd4a (PR #611).
