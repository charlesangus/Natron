# M735 - UV View Display

First member of F46 - UV Editor (user, 2026-12-03). Adds a UV mode to the viewer: the viewed node's
geometry drawn in UV space, with a UDIM tile grid, an optional texture behind the layout, and a stretch
heat map. Native geometry and USD meshes are both shown; only native geometry is editable, which
M736 - GeoUVEdit Select And Transform adds.

Code (2026-12-03):
- Native UVs are a vertex attribute `uv`, float, tuple 3 (`Engine/Nodes/Geometry/GeoPrimitive.cpp`
  ~207-210); GeoUVFlatten writes vertex `uv`, GeoUVLayout keeps whichever class exists (F11 - Texture
  Painting, `Engine/Nodes/Geometry/docs/GeoUVFlatten.md`, `GeoUVLayout.md`). Island and pack code:
  `Engine/Geo/GeoUV{FlattenSolver,Islands,Pack}.*` (F11).
- USD meshes carry `primvars:st` (indexed or not); `USDWrite.cpp` ~1192 shows the read pattern.
- Nothing draws UVs in 2D today. The 3D view is `Gui/SceneViewport.{h,cpp}`; the viewer's 2D/3D switch is
  M430's `view3D` knob (`Engine/ViewerInstance.h` ~110) and `isShowingScene()` (`Gui/ViewerTab.cpp`).
- The view control on the toolbar is M734 - Viewer Camera Controls.

## Scope

**In:**
- A **UV** entry in M734's view control. UV mode is an orthographic 2D view of the viewed node's
  geometry in UV space, with pan and zoom like the 2D viewer.
- UDIM tile grid (0–1 tile outlined, tile numbers shown for occupied tiles), UV wireframe of every face,
  points shown on request.
- Sources: native geometry vertex `uv` (point `uv` if no vertex one), a **UV Attribute** choice listing
  the detail's float2/float3 vertex and point attributes; USD meshes' `primvars:st` (or another chosen
  texcoord primvar), read-only.
- Texture background: an image from a chosen viewer input, drawn across the 0–1 tile, with opacity.
- Stretch display: per-face area and angle distortion as a heat map, in UV mode and on the meshes in 3D;
  a checker texture override in 3D.

**Out:**
- Editing: M736 - GeoUVEdit Select And Transform, M737 - UV Pins And Interactive Flatten,
  M738 - UV Align Straighten And Snap.
- Editing USD `primvars:st` (user, 2026-12-03: view only).

**Edge cases:**
- No UV attribute: UV mode shows the empty grid and a "no UVs" note.
- Several meshes: all drawn, the selected prim or group highlighted.
- Heavy meshes: draw from a GPU line buffer rebuilt only when the geometry hash changes; F4's draw
  budgets apply.

**Assumptions:**
- Unconfirmed: the texture background picks from the viewer's inputs rather than any node.

## Decisions

- 2026-12-03 — Full UV editor, native editable, USD view only (user).
- 2026-12-03 — UV is a mode of the viewer's camera/view control (user: "add proper camera controls
  (free/look through/top/sides/uv/etc.) to the viewer toolbars").
- 2026-12-24 — Review round 1 (PR #799, 19 findings) all fixed in 7c49107794: UV re-reads keyed on the read meshes' changes (not stage edit counts or time), selection uploads only a highlight buffer, instance meshes shown, an explicitly chosen UV attribute no longer falls back to st/uv, UDIM tile cap removed.
- F46 UAT round 1 (user, 2026-12-26): point/vertex/prim numbers and other label overlays must draw in the UV view, at UV positions.
- F46 UAT round 1 (user, 2026-12-26): replace the plain checker with a procedural labelled grid in the style of the CC-BY UV-Checker-Grid (high-contrast cells, coordinate labels, corner markers, up/right arrows) plus a large UDIM tile number per tile; no repo asset; also usable as the UV-view background.
- F46 UAT round 1 (user, 2026-12-26): viewer went sticky after switching between GeoUVEdit and TexturePaint (possibly toggling 2D/3D); recreating the viewer then said 'no uv attribute'. Fix the stall, and make the UV note distinguish 'no geometry yet' from 'no uv attribute'.

## Phase 735.1: UV mode

- [x] M735.P1.T1 — UV-space mesh extraction
  - files: `Engine/Geo/GeoUVView.{h,cpp}` (new), `Engine/CMakeLists.txt`, `Tests/GeoUVView_Test.cpp` (new)
  - approach: a pure function taking a `GeoDetail` (or a USD mesh's face counts, indices and texcoord
    primvar with its interpolation) and an attribute name, returning UV edge segments, face triangles with
    face IDs, and occupied UDIM tiles. Handles vertex, point and faceVarying/varying interpolation.
  - verify: gtests on a GeoPrimitive grid and a hand-built USD mesh with indexed `st`: segment counts,
    tile set {1001, 1002} for a mesh spanning two tiles, empty result without UVs.
  - size: M

- [x] M735.P1.T2 — UV mode in the scene viewport
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/SceneToolBar.cpp`
  - approach: add a UV view mode beside the axis views: orthographic 2D camera with pan/zoom/frame; draw
    the tile grid and labels, then the wireframe from P1.T1's buffers (rebuilt on geometry hash change);
    add **UV** to M734's control and a UV Attribute chooser on the toolbar in UV mode.
  - verify: build passes; M734's GUI script still passes.
  - size: L

- [x] M735.P1.T3 — UV mode GUI script
  - files: `Tests/gui/m735_uv_view.py`
  - approach: view a GeoPrimitive grid with GeoUVProject, switch to UV, grab the viewport and check the
    wireframe covers tile 1001 (pixel probe), switch UV Attribute, frame; view a USD mesh with `st`.
  - verify: passes under Xvfb.
  - size: M

- [x] M735.P1.T4 — Pause the 3D render while in UV mode
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/SceneUVView.{h,cpp}`
  - approach: while UV mode is shown, stop the Hydra/3D renderer from rendering frames behind the UV view (no draws, no progressive passes, aborting any in flight); leaving UV mode resumes it with the 3D state intact. The UV data read stays live.
  - verify: `m735_uv_view.py` checks the scene render counter does not advance while in UV mode and does after leaving it.
  - size: M

## Phase 735.2: Display aids

- [x] M735.P2.T1 — Texture background in UV mode
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/SceneToolBar.cpp`
  - approach: a toolbar choice of viewer input plus opacity; fetch that input's image as a live texture
    the way M233 - Live Node Textures does, and draw it on the 0–1 quad under the wireframe.
  - verify: GUI script `m735_uv_view.py` extended: a Constant red input makes the tile red at a probe.
  - size: M

- [x] M735.P2.T2 — Stretch metrics
  - files: `Engine/Geo/GeoUVView.{h,cpp}`, `Tests/GeoUVView_Test.cpp`
  - approach: per-face area ratio (UV area / 3D area, normalised by the mesh total) and angle distortion
    (max deviation of triangle angles), mapped to a blue–white–red ramp value.
  - verify: gtests: an isometric projection gives ~0 distortion, a non-uniformly scaled UV gives the
    expected area ratio.
  - size: M

- [x] M735.P2.T3 — Stretch heat map and checker display (UV-mode half; 3D stretch and Checker split to P2.T5, P2.T6)
  - files: `Gui/SceneViewport.{h,cpp}`, `Gui/SceneToolBar.cpp`
  - approach: toolbar toggles: Stretch (area/angle) colours faces in UV mode and overrides mesh display
    colour in 3D; Checker swaps in a procedural checker texture on viewed meshes in 3D only.
  - verify: GUI script extended: stretch toggle changes a face probe colour on a stretched mesh.
  - size: M

- [x] M735.P2.T5 — Stretch colours on the meshes in 3D
  - files: `Gui/SceneViewport.{h,cpp}` (`SceneViewportRenderer::serviceDisplayOverrides`), `Gui/SceneUVView.{h,cpp}`, `Gui/SceneToolBar.cpp`, `Engine/Nodes/Scene/SceneDisplayOverrides.{h,cpp}` if the merge needs it
  - approach: run the UV read in 3D while Stretch is on; build per-face colours (USD meshes per face; native geometry per primitive via `partitionElementValues` / `index->indexPath`) and merge them into the viewer's `displayColor` overrides in `serviceDisplayOverrides`, beside the editor's overrides and the Colour visualiser's `GeoDisplay::displayOverrides()` (Stretch wins while on). Viewer-only, never in scene output. Enable `sceneUVStretch` in 3D too.
  - verify: `m735_uv_view.py`: in 3D, Stretch Area changes a mesh pixel's colour vs Off; Off restores it.
  - size: L

- [x] M735.P2.T6 — Checker texture on the meshes in 3D
  - files: `Engine/Nodes/Scene/SceneDisplayOverrides.{h,cpp}`, `Gui/SceneViewport.{h,cpp}`, `Gui/SceneToolBar.cpp`
  - approach: extend `SceneDisplayOverride` with a second private material: a UV texture reader on the mesh's chosen texcoord primvar (find how native geometry names its UV primvar when converted) sampling a generated 8x8-per-tile checker image, served beside the scene like the existing displayColor material. Toolbar toggle `sceneUVChecker`, 3D only; `natronSceneUVChecker` property, `setUVChecker(bool)`. Viewer-only.
  - verify: `m735_uv_view.py`: in 3D, Checker on makes two nearby mesh probes differ; off restores the original colour.
  - size: L

- [x] M735.P2.T4 — Check F11 - Texture Painting's UV tools in the UV view
  - files: `Tests/gui/m735_uv_view.py`; reads F11's UV code (`Engine/Geo/GeoUV{FlattenSolver,Islands,Pack}.*`, `Engine/Nodes/Geometry/GeoUVFlatten.*`, `GeoUVLayout.*`)
  - approach: the user accepted F11's UV operators without testing them, because there was no UV viewer. View the output of each F11 UV operator (GeoUVProject, GeoUVFlatten, GeoUVLayout) on native geometry in UV mode. Check how their seams and islands look: islands do not overlap, seams match the 3D cuts, layout fills the tile, stretch heat map shows sane values. Extend the GUI script with the checks and file every defect found as an inbox entry or a task here.
  - verify: the script passes under Xvfb. Screenshots of each operator's UV layout are sent to the user, one file each.
  - size: M

**Verification gate:** release build, full ctest, the UV GUI script under Xvfb; screenshots (UV mode,
texture background, stretch) shared and approved; UAT collected at F46 - UV Editor.
- 2026-12-18 — The user accepted F11 - Texture Painting's UV operators untested because there is no UV viewer yet (user). They are checked in the UV view by M735.P2.T4 once UV mode lands.
- F46 UAT round 1 (user, 2026-12-26): the sticky viewer is TexturePaint slowing with every stroke (sessions recomposed on every rebuild), not UV editor code; fixed as follow-up M1078 - TexturePaint Incremental Compose, F46 ships without it. The misleading 'no uv attribute' note is fixed in F46.
- 2026-12-27 — (user, F46 UAT round 2) Shortcuts must be left-hand friendly (no Shift+F12-style keys that need the right hand off the pen/mouse). UV checker: tone down colours and contrast, add an opacity control on the checker button (right-click, as other viewer buttons do).
