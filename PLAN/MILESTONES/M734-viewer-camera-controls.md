# M734 - Viewer Camera Controls

The 3D viewer's view modes (Perspective, Front, Back, Left, Right, Top, Bottom) and look-through cameras
are reachable only from a right-click menu and shortcuts. Now that F40 - 3D Viewer Tools has three
toolbars, this milestone puts a proper view control on them (user, 2026-12-03). M735 - UV View Display
adds a UV entry to the same control, and M739 - Look-Through Plate Background adds the plate toggle
beside it.

Code (origin/feature/f40-3d-viewer-tools, 2026-12-03):
- `SceneViewportRenderer::ViewModeEnum` (`Gui/SceneViewport.h` ~149), `setViewMode` (`SceneViewport.cpp`
  ~7856, widget wrapper ~17706), `kViewModes` table with shortcut IDs (~10544).
- `SceneViewport::populateViewMenu` (~20705) and `populateLookThroughMenu` build the context menus;
  `setLookThroughCamera` (`SceneViewport.h` ~811).
- Toolbars: `Gui/SceneToolBar.{h,cpp}` (M602), GUI script `Tests/gui/m602_viewer_toolbars.py`.

## Scope

**In:**
- A view control on the 3D viewer's top bar: a button showing the current view (Free, a camera's name, or
  Front/Back/Left/Right/Top/Bottom) with a menu of the free view, every scene camera (look through), and
  the axis views. It reflects changes made by shortcuts or the context menu.
- Leaving look-through returns to the free camera where it was.

**Out:**
- The UV entry: M735 - UV View Display.
- The plate background toggle: M739 - Look-Through Plate Background.
- New view modes or camera navigation changes.

**Edge cases:**
- The looked-through camera is deleted or pruned: the control falls back to Free.
- Many cameras: the menu lists them by prim path, sorted, the same list as `populateLookThroughMenu`.
- The toolbar must still fit 1920x1080 (M511's fit rules).

**Assumptions:**
- Unconfirmed: the control sits on the top bar of F40's three bars.

## Phase 734.1: Control

- [x] M734.P1.T1 — View control on the scene toolbar
  - files: `Gui/SceneToolBar.{h,cpp}`, `Gui/SceneViewport.{h,cpp}`
  - approach: add a tool button with a popup menu filled by the existing `populateViewMenu` and
    `populateLookThroughMenu` (refactor them to fill any QMenu). Emit a signal from the viewport when view
    mode or look-through changes and update the button's text and icon from it.
  - verify: build passes; `Tests/gui/m602_viewer_toolbars.py` and `m511_viewer_toolbar_fit.py` still pass.
  - size: M

- [x] M734.P1.T2 — View control GUI script
  - files: `Tests/gui/m734_viewer_camera_controls.py`
  - approach: load a scene with two cameras; pick each camera, Top, and Free from the control and check
    `lookThroughCamera()`/view mode; press the Top shortcut and check the button text follows; delete the
    looked-through camera and check it shows Free.
  - verify: the script passes under Xvfb at 1920x1080.
  - size: M

**Verification gate:** release build, full ctest, and the GUI scripts above pass under Xvfb; screenshots
of the toolbar with the menu open shared with the user and approved; UAT AppImage with steps `.md`.

## Decisions
- 2026-12-14 — (user) One icon-only control on the top bar (`Gui/SceneTopBar`) replaces both the Look Through and View buttons; its menu holds the free view, every camera and the axis views. The brief's "SceneToolBar" and line pointers were stale: the top bar is SceneTopBar and the populate*Menu(QMenu*) refactor already exists.
- 2026-12-14 — Axis views no longer overwrite the free camera: choosing Free (or V) after Top/Front returns to the last free pose instead of starting perspective from the axis angle (confirm at UAT). A looked-through camera that disappears drops back to the free perspective view, not to whatever axis view preceded the look-through.
- 2026-12-14 — m602_viewer_toolbars' two node-handle checks fail on main too (`/geo/mesh_0` path after GeoToUSD's prefix change); M864 - USDEditTransform Handles After Rename owns the fix. Not an M734 regression.
- UAT accepted 2026-12-18 (user).
