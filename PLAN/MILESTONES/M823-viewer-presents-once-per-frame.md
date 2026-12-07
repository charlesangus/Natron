# M823 - Viewer Presents Once Per Frame

The scene viewer's Storm render-thread path caps a camera orbit at about 30 fps on a 60 Hz display, on main and on F41 - Native Geometry Scene Index alike. M626 - Native Geometry Viewer Bench And Checks measured it on a cloud RTX 3090 (`trivial_cube_orbit` 30.0 fps on main and 30.2 on the Feature; `million_copy_orbit` 29.9 on main, with one segment at 57.7). The user closed M626.P1.T4 at parity on 2026-12-07 (option A) and moved its fps targets here (inbox entry 2026-12-07T17:30:00Z). This milestone changes F4 - Heavy Scene Viewer's present scheduling. Consultant diagnosis: `paintGL` only shows the last finished frame. The frame it owes starts on `frameSwapped`, or after the `kFrameStartFallbackMs` (50 ms) fallback. When the render thread's fence signals, `pollPresent()` calls `update()`, and that second paint presents the frame. So every new frame costs two vsync-paced swaps, which gives 30 fps at 60 Hz. The fix direction: a camera move starts the owed frame at once, with no paint that only reuses the old frame, and only `pollPresent` paints and swaps. The `frameSwapped` wait stays for the first frame and for resizes.

Code on main: `kFrameStartFallbackMs` is at `Gui/SceneViewport.cpp` ~251, the fallback timer and the `frameSwapped` connection at ~13698-13705, `startOwedFrame()` at ~14353, `pollPresent()` at ~14504, and `paintGL()` at ~18570. `paintGL` sets `frameStartOwed` at ~18637-18641, and increments `natronScenePaintCount` and `natronScenePresentedFrames` at ~18806-18810. The bench is `tools/bench/geo_instancing_bench.py` (presets `trivial_cube_orbit` and `million_copy_orbit`). It is on the M626 branch and lands with F41. It counts presented frames over wall time and drives the next mouse move once a frame has presented.

## Scope

**In:**
- One paint, and one swap, per presented frame while the camera moves on the Storm render-thread path.
- A camera move starts the owed frame immediately. The `frameSwapped` wait (and its fallback) stays for the first frame after the widget is shown, and for resizes.
- Fps targets inherited from M626: `trivial_cube_orbit` well above 30 fps, and `million_copy_orbit` at 30 fps or more, on a cloud RTX 3090 with vsync on, before and after in one sitting.
- A GUI check, runnable under Xvfb, that paints during an orbit stay close to presented frames.

**Out:**
- The cost of drawing heavy scenes, budgets and demotion (F41 - Native Geometry Scene Index, M626 - Native Geometry Viewer Bench And Checks).
- The 2D image viewer's present path.
- The non-render-thread path (`usesRenderThread` false, or a non-Storm delegate), which renders inside the paint.

**Edge cases:**
- M626's run 2 kept the ~30 fps ceiling with `__GL_SYNC_TO_VBLANK=0`, so vsync alone does not explain the cap. P1.T1 must show where the second swap or wait comes from before the fix is designed: Qt's own swap interval, the compositor, or the bench's drive pacing.
- A window that is not composed (hidden, or minimised) never emits `frameSwapped`. The first frame keeps the 50 ms fallback.
- Overlay-only paints (gizmo hover, stand-in boxes, the composing status) must still paint. They must not start or present a render-thread frame they do not own.
- A load, sync or stand-in hold (`renderThreadBusy`, `stageAwaitsTakeIn`, `standInHoldsFrames`) still defers the frame start. A move during the hold must not queue more than one owed frame.
- The camera can move faster than frames finish. There is at most one frame in flight (`presentPacer.inFlight()`), and the newest camera wins when it ends. Moves in between must not queue a backlog.
- The UI must stay responsive: starting frames on input must not starve input handling on the main thread.

**Assumptions:**
- The ceiling is the same on any 60 Hz display, so the GUI check can use paint and present counts under Xvfb. Only the fps targets need a real GPU.

## Phase 823.1: Confirm

- [ ] M823.P1.T1 — Count paints, swaps and frame starts per presented frame
  - files: `Gui/SceneViewport.cpp` (`paintGL` ~18570-18810, `startOwedFrame` ~14353, `pollPresent` ~14504, the `frameSwapped` connection ~13705), `tools/bench/geo_instancing_bench.py` on the M626 branch
  - approach: add counters published as properties next to `natronScenePaintCount`: frame starts by trigger (`frameSwapped`, fallback, other), presenting paints, and paints that only reused the old frame. Record the wall time from frame start to fence signal, and from signal to presenting paint. Run `trivial_cube_orbit` on a cloud RTX 3090 with vsync on, then with `__GL_SYNC_TO_VBLANK=0` (cloud-gpu skill, one sitting). Write in Decisions where each 16.7 ms goes, and whether the second swap or the bench's drive pacing makes the cap.
  - verify: a Decisions entry gives paints per presented frame and the start/present timings for both runs, and confirms or corrects the two-swap diagnosis.
  - size: L

## Phase 823.2: Fix

- [ ] M823.P2.T1 — Start the owed frame on a camera move, present only from the poll
  - files: `Gui/SceneViewport.cpp` (`paintGL` frame-start block ~18630-18660, `startOwedFrame` ~14353, `pollPresent` ~14504, camera input paths such as `mouseMoveEvent` ~19097, `resizeGL` ~18523), `Gui/SceneViewport.h` (~2376)
  - approach: as P1.T1's Decisions entry directs. With the two-swap diagnosis confirmed: when the camera moves and a scene frame is already up, start the frame for the new view right away (through `startBackgroundFrame()` under the same guards `startOwedFrame` uses), with no paint whose only effect is to reuse the old frame. Then `pollPresent()`'s `update()` is the only paint that swaps for that frame. Keep `frameStartOwed`, the `frameSwapped` wait and the fallback for the first frame after show and for resizes. Overlay changes still ask for a paint. Comments follow the comment-policy skill.
  - verify: under Xvfb, `natronScenePaintCount` over `natronScenePresentedFrames` during a 4 s orbit of a small scene stays at or below 1.2 (it is about 2 before the fix, as P1.T1 recorded). The existing scene viewer GUI checks pass (`build.sh --gui` with `Tests/gui/scene_viewer_navigation.py`, `scene_viewer_budget.py`, `m336_stand_in.py` and `m336_bounded_fill.py`).
  - size: L

## Phase 823.3: Checks

- [ ] M823.P3.T1 — GUI check: one paint per presented frame while orbiting
  - files: `Tests/gui/scene_viewer_present_once.py` (new), following `Tests/gui/scene_viewer_navigation.py`
  - approach: load a small generated scene (a cube), orbit for 4 s with synthesised drags, the next drag sent once a frame has presented (as the bench does, with a 100 ms fallback). Require presented frames > 0, paints/presented ≤ 1.2, and the last presented camera equal to the final view once the drag stops. Also resize the window mid-orbit and require a frame at the new size.
  - verify: `build.sh --gui Tests/gui/scene_viewer_present_once.py` passes on the fixed branch. A local Xvfb run against a main AppImage fails the ratio check.
  - size: M

- [ ] M823.P3.T2 — Fps on a cloud RTX GPU, before and after
  - files: `tools/bench/geo_instancing_bench.py`, results in Decisions
  - approach: on one cloud RTX 3090 (or the closest RTX the cloud-gpu skill can rent, recorded) with vsync on, run `trivial_cube_orbit` and `million_copy_orbit` on a main AppImage and on this branch's AppImage in one sitting. Use the bench's default segments, within the bench runtime budget. Record fps per segment and paints per presented frame in Decisions.
  - verify: `trivial_cube_orbit` after the fix is well above 30 fps, near the display's refresh rate. `million_copy_orbit` after is at 30 fps or more, and not below main. Paints per presented frame are about 1.
  - size: M

**Verification gate:** `Tests/gui/scene_viewer_present_once.py` and the existing scene viewer GUI checks pass in a remote gate (`--gui`); full release ctest green; P3.T2's cloud RTX run (vsync on, before/after in one sitting) shows `trivial_cube_orbit` well above 30 fps and `million_copy_orbit` ≥30 fps, recorded in Decisions.
