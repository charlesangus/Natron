# M799 - 3D Viewer Camera Gates

While looking through a camera in the 3D viewer, draw the render-resolution gate and the film-back gate, and dim everything outside them with an adjustable mask. Today the look-through keeps the camera's vertical aperture (`lookThroughCamera`, `Gui/SceneViewport.cpp` ~:2379, ~:2490) but draws no gate. Set dressers compose shots against these gates.

Code (origin/main, 2026-12-05):
- `Gui/SceneViewport.{h,cpp}`: `lookThroughCamera()` (~:2379), aperture handling (~:2490), overlay drawing.
- `Gui/SceneGuides.{h,cpp}`: draws scene guide prims only, not gates.
- Render resolution: the render-settings resolution the viewer's USDRender uses (`UsdRenderSettings` resolution and pixel aspect, or the project format when none is authored).

## Scope

**In:**
- Resolution Gate: the frame of the render resolution (and pixel aspect) fitted to the camera's aperture by the camera's fit rule.
- Film Gate: the camera's horizontal and vertical aperture rectangle, plus aperture offsets.
- Gate Mask: everything outside the active gate is dimmed, with Mask Opacity (0–1, default 0.6) and colour. It is drawn as an overlay only; the viewer image itself is never changed (project rule: viewer shows data exactly).
- Controls: a Gates menu on the 3D viewer's top toolbar (Resolution Gate, Film Gate, Mask, Mask Opacity), saved as viewer settings. It is active only while looking through a camera.
- The gate frames follow camera animation and viewport resizes.

**Out:**
- Safe action and title areas, composition grids, and 2D-viewer guides: not chosen (user, 2026-12-05). No milestone.

**Edge cases:**
- A camera with no aperture authored: the USD defaults (20.955 × 15.2908 mm).
- The viewport aspect is narrower than the gate: the gate fits the width and the mask covers the top and bottom.
- Orthographic cameras: the gate is from the ortho aperture.

## Phase 799.1: Gates

- [ ] M799.P1.T1 — Gate maths
  - files: `Gui/SceneCameraGates.{h,cpp}` (new), the Gui sources list, `Tests/SceneCameraGates_Test.cpp` (new)
  - approach: Pure functions from camera aperture and offsets, render resolution and pixel aspect, and viewport size, to the gate rectangles in viewport pixels, for both fit directions.
  - verify: gtests. A 16:9 resolution on a 4:3 film back in a 1000×1000 viewport gives the expected rectangles. An aperture offset shifts the film gate.
  - size: M
- [ ] M799.P1.T2 — Overlay and toolbar menu
  - files: `Gui/SceneViewport.cpp` (overlay drawing while looking through), `Gui/SceneToolBar.cpp`, `Engine/Settings.{h,cpp}`, `Tests/gui/m799_camera_gates.py` (new)
  - approach: Draw the gate outlines and the mask quads after the scene, in the overlay pass, from `SceneCameraGates`. Add the menu and settings.
  - verify: Xvfb script. Look through a 2.39:1 camera, enable Resolution Gate and Mask: the pixels outside the gate are dimmed by the opacity and the pixels inside are identical to a gate-off capture. Screenshot.
  - size: M

**Verification gate:** CI green. Release gate green with `--gui` running `Tests/gui/m799_camera_gates.py`. `SceneCameraGates_Test` passes. A screenshot is shared.

## Decisions
- 2026-12-05 — Resolution and film gates with a mask only. No safe areas, grids or 2D-viewer guides (user, grill).
