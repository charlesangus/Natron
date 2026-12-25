# M739 - Look-Through Plate Background

First member of F47 - Geometry Pin Alignment (user, 2026-12-03). While looking through a camera, the 3D
viewer can show a 2D image (the plate) behind the scene, fitted to the camera's film back, so geometry can
be judged wireframed over the plate. A generic viewer feature: GeoPin (M740) turns it on with its plate
input, but any layout or match-move check can use it.

Code (2026-12-03):
- Look-through: `SceneViewport::setLookThroughCamera` (`Gui/SceneViewport.h` ~811 on F40); overlays use
  `lookThroughCamera()` (`SceneViewport.cpp`). Wireframe: `eDrawModeWireframe` (~127 on F40).
- No plate or background image exists in the 3D view.
- Node images as GL textures: M233 - Live Node Textures and M430's `SceneDisplayBinding`
  (`Engine/Nodes/Scene/SceneDisplayBinding.*`, F11 - Texture Painting).
- View control on the toolbar: M734 - Viewer Camera Controls.

## Scope

**In:**
- Viewer settings: Plate on/off, Plate Source (one of the viewer's inputs), Plate Opacity.
- When on and looking through a camera, the source image is drawn behind the scene, filling the camera's
  film window (aperture and film offset, matching how a render of that camera frames the image); geometry
  draws over it in any draw mode.
- A plate toggle beside M734's view control, enabled only in look-through.
- A hook a node interact can use to request the plate from one of its own inputs while its panel is open
  (GeoPin's use).

**Out:**
- Lens distortion on the plate: F34 - Scene Lens Distortion.
- Plates in free or axis views.

**Edge cases:**
- Plate aspect differs from the camera aperture: the plate fills the film window horizontally and keeps
  its pixel aspect, like a render of that camera at the plate's format.
- The source has no image at this frame: nothing drawn, no error.
- The plate follows the current frame and invalidates with its upstream like any viewer image.

**Assumptions:**
- Unconfirmed: the plate fits the camera's film back like a render.

## Decisions

- 2026-12-25 (user, F47 UAT round 1): the plate keeps obeying its alpha (transparent areas show the scene background), and this is documented in the tooltips and docs. A plate input with no alpha channel ignores alpha and draws fully opaque.

- 2026-12-23 — A node interact's plate override shows the plate even with Plate Enabled off: the override exists so GeoPin can show its own plate without touching the viewer's knobs; it clears when the owner's panel closes or either node goes away.
- 2026-12-23 — Film offset moves the scene within a fixed, centred film window rather than moving the plate: the look-through conform keeps the offset window centred, matching a render of that camera; the GUI check tests the cube's position relative to the plate.
- 2026-12-23 — The plate goes through the viewer's gain and display transform but not the camera's exposure, so an opaque plate at full opacity matches the 2D viewer.

## Phase 739.1: Plate

- [x] M739.P1.T1 — Plate settings and texture source
  - files: `Engine/ViewerInstance.{h,cpp}`, `Gui/SceneViewport.{h,cpp}`
  - approach: add viewer knobs `plateEnabled`, `plateInput` (choice over viewer inputs), `plateOpacity`;
    fetch the chosen input's image at the current frame as a GL texture through the live-texture path
    M233 uses, refreshing on frame change and upstream invalidation. Add an API for a node interact to
    supply a plate source node while its panel is open, overriding the viewer choice.
  - verify: build passes; a gtest or GUI probe confirms the texture is fetched for the chosen input.
  - size: L

- [x] M739.P1.T2 — Draw the plate behind the scene
  - files: `Gui/SceneViewport.{h,cpp}`
  - approach: in look-through, before the Hydra pass, draw a quad covering the camera's film window
    (from the camera's horizontal/vertical aperture and offsets and the viewport fit), textured with the
    plate at the set opacity; depth writes off so the scene draws over it.
  - verify: GUI script below.
  - size: L

- [x] M739.P1.T3 — Plate toggle on the toolbar
  - files: `Gui/SceneToolBar.cpp`
  - approach: a checkable plate button and opacity slider next to M734's view control, enabled only
    while looking through a camera, bound to the knobs from P1.T1.
  - verify: GUI script below; `m511_viewer_toolbar_fit.py` still passes.
  - size: M

- [x] M739.P1.T4 — Plate GUI script
  - files: `Tests/gui/m739_plate_background.py`
  - approach: viewer input 1 = a Constant red at 1920x1080, a scene with a camera and a small cube; look
    through, enable the plate: a corner pixel is red and a pixel at the cube's centre is not; change the
    camera's film offset and check the cube moves relative to the red region (the film window stays
    centred in the viewport, as in a render of that camera); leave look-through and the plate disappears.
  - verify: passes under Xvfb.
  - size: M

**Verification gate:** release build, full ctest, GUI scripts under Xvfb; screenshots of a wireframe
mesh over a plate shared and approved; UAT collected at F47 - Geometry Pin Alignment.
