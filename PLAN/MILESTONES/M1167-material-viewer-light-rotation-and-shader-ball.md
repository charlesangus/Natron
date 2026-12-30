# M1167 - Material Viewer Light Rotation And Shader Ball

F67 - Material Editing UAT feedback (user, 2026-12-29), on the material/shader node viewer from M1084 - Material Node Viewing:
- Click-drag in the material viewer should rotate the scene lighting (the dome/environment) around the subject, so the material can be inspected from different light directions.
- Improve the shader ball. Refer to the ASWF Standard Shader Ball (`.local/StandardShaderBall`, `standard_shader_ball_scene.usda`; never copy it or ship its assets): match its features — a base and a sphere-like subject with an inset/cut-away showing a different curvature and the interior, thin parts that show transmission and subsurface, areas that show displacement and texture scale, a reference ground with a pattern — with our own geometry. Check its licence and README for what may be learned from it.

## Scope

**In:**
- Drag to rotate the lighting in the material viewer (the camera stays put); a way to reset it.
- A new built-in shader ball with the reference's features, used by the shader view's ball option.
- Tests for the rotation's effect on the preview and for the new ball's presence; screenshots to the user before sign-off.

**Out:**
- Copying the ASWF ball's geometry, textures or layout.
- A ground with numbers or letters (it would need a shipped texture).

**Edge cases:**
- Unlit views (patterns, values) have no lights: a drag there falls through to the selection rectangle as now. A lit Tile does rotate.
- With no Environment set, the default dome and key light rotate together, so the drag still changes the picture (today rotation only reaches the environment dome, `ShaderViewScene.cpp` ~599-606).
- Tilt clamps to ±90°; rotation is not wrapped (display range -180..180).
- Middle, Alt, Ctrl-pick and right-button presses keep their meanings; only a plain left press on a lit shader view rotates.
- The ground and the grey core take fixed neutral materials, are not in `bindingPaths`, and are left out of the camera framing. Tile and Sphere stay as they are.
- With UDIM Tile ≠ 1001 the ball's st is offset as today; the ground's st never is.

**Assumptions:**
- Storm, Cycles and MoonRay apply a parent Xform's transform to dome and distant lights.
- Every edit already aborts the stale cook (`abortCooksStaleAfterEdit` / `LoopEndCooks::eStaleWhenEdited`, `ShaderView.cpp` ~848), so the drag needs no new cancel path. If the drag shows main-thread gaps or slow cancels, split the lights into their own sublayer.
- The reference ball is CC BY 4.0; only the README's feature list is used.

## Phase 1167.1: Light rotation

- [x] M1167.P1.T1 — Rotate the whole light rig, with Light Rotation and Light Tilt
  - files: `Engine/Nodes/Scene/Shaders/ShaderViewScene.{h,cpp}`, `ShaderView.{h,cpp}`, `Engine/ViewerInstance.{h,cpp}`, `Tests/Scene/ShaderViewScene_Test.cpp`
  - approach: rename `environmentRotation` to `lightRotation` ("Light Rotation") on the ShaderView and the Viewer (kViewerParamShader*), no alias; add `lightTilt` ("Light Tilt", -90..90, not animated). `SceneSettings` gets both. `authorLights` makes the lights scope a `UsdGeomXform` (a Scope can't carry a transform) with rotateY(rotation) then rotateX(tilt) about the subject; drop the dome's own rotateY. Hash both and add them to `isShaderViewKnob`. Tooltip: "The lights' turn about the up axis, in degrees; drag in the viewer to set it."
  - verify: gtest: for the neutral dome+key rig and the environment rig, the key's world direction and the dome's world Y rotate by 75° yaw and 30° tilt; a NaN tilt warns; the existing rotation test (~468) updated for the parent transform.
  - size: M
- [x] M1167.P1.T2 — Drag and double-click in the viewer set the lights, one undo per gesture
  - files: `Gui/ViewerGL.cpp` (+ViewerGLPrivate), `Gui/ViewerTab.{h,cpp}`
  - approach: in `mousePressEvent`, before the selection-rectangle branch (~2675), a plain left press while `getActiveShaderViewInfo()` reports `shown && lit` enters `eMouseStateRotatingShaderLights`. On move, 0.5°/px horizontal → Light Rotation, vertical → Light Tilt (clamped), through `ViewerTab::editViewerKnobs(tr("Rotate Lights"), …, gestureKey)` so a drag is one undo entry (as plate opacity, `ViewerTab.cpp` ~1027); size-all cursor while dragging. `mouseDoubleClickEvent` resets both to 0 as one undo when no overlay took it. The shader view row (top toolbar) gets a Light Tilt box beside Light Rotation and a "Reset Lights" button, enabled only when lit (`refreshShaderViewRow` ~2468). Knob writes only; no display-only rotation.
  - verify: P1.T3's GUI test.
  - size: M
- [x] M1167.P1.T3 — GUI test of the light drag
  - files: `Tests/gui/shader_view_light_drag.py` (new), `Tests/gui/shader_view_row.py` (renamed knob refs)
  - approach: modelled on `shader_view_drag.py`. An open_pbr_surface on the Shader Ball in Storm, then Cycles; drag 200 px. Check the knobs changed, screen pixels changed, main-thread gaps under 100 ms (Storm on software GL: 250 ms, as in shader_view_drag.py), the settled picture matches a fresh render at the final values, one undo restores 0/0, a double-click resets, and a pattern view's drag leaves the knobs alone. Save before.png and rotated.png.
  - verify: passes in the remote gate.
  - size: M

## Phase 1167.2: New shader ball

- [x] M1167.P2.T1 — Generate our own ball with the reference's features
  - files: `Engine/Nodes/Scene/Shaders/ShaderViewScene.{h,cpp}`, `Tests/Scene/ShaderViewScene_Test.cpp`
  - approach: replace `buildShaderBall` (~478-530) with procedural code on the file's lathe, sector and arc helpers; no asset file, nothing in LFS. (a) a sphere shell, outer radius R, thickness ~0.12R, with an inner surface; (b) a wedge cut-away off-centre to the camera with flat walls and bevelled edges, showing the cut section and interior; (c) an inner 18% grey core; (d) a flared base rim thinner than the shell plus a tapering fin under it (thickness 0 to 0.1R) for transmission and subsurface falloff; (e) a flat shoulder facet for reading texture scale; (f) a ground disc with a two-tone grid from a displayColor primvar read by a fixed UsdPreviewSurface. Axis-aligned UVs at even texel density, padded islands in 0-1, 1 st unit = 1 scene unit × Size; dense enough to displace. `Scene::neutralPaths` for the core, ground and their material; the camera frames the ball alone; ground and core authored only when lit.
  - verify: gtest: one binding path; neutral prims only when lit and unbound; st in [0,1] with no overlapping islands; planar cut-wall normals; measured shell thickness; varying fin thickness; bounded polygon count (~395); framing fits at any size (~360).
  - size: L
- [x] M1167.P2.T2 — Bind only the ball and keep the swatch alpha honest
  - files: `Engine/Nodes/Scene/Shaders/ShaderView.cpp` (~1094 binding loop, Color-layer alpha), `ShaderView.h` doc comment, `Tests/Scene/ShaderView_Test.cpp`
  - approach: leave `neutralPaths` out of binding and out of the MoonRay negated-pass difference. The ground is primary-visible, so alpha becomes ball plus ground; update the class comment and the Shape tooltip. Unlit views author no ground or core.
  - verify: a lit ball render has a non-zero ground pixel outside the ball; an unlit ball render matches the old coverage rule; Cycles and MoonRay render without warnings.
  - size: M


- [ ] M1167.P2.T3 — Replace the generated ball with the ASWF Standard Shader Ball
  - files: Engine/Nodes/Scene/Shaders/ShaderViewScene.{h,cpp}, a new bundled ball asset under the app's resources, install/packaging rules, Gui/AboutWindow.cpp third-party licences, Tests/Scene/ShaderViewScene_Test.cpp, Tests/Scene/ShaderView_Test.cpp, docs
  - approach: ship only the ball's own prims from .local/StandardShaderBall (CC BY 4.0) as a trimmed binary layer, not the room, walls, cards, camera or environment. Normalise units, up axis and size to the current ball so Size still works. The material under test binds only to the ball's material_surface; the rest keep a neutral material that renders in Storm, Cycles and MoonRay. Keep the generated ground with its grid (always on) and the light rig. Remove the generated ball code. Add the attribution, licence text and a note of the changes made to the About window's third-party licences.
  - verify: full ctest and the F67 GUI scripts in a remote gate; screenshots of the new ball in Storm and Cycles to the user
  - size: L

**Verification gate:** `tools/ci/remote/build.sh release --tests --gui "Tests/gui/shader_view_light_drag.py Tests/gui/shader_view_row.py Tests/gui/shader_view_drag.py Tests/gui/shader_view_workflow.py"` green, including the new ShaderViewScene and ShaderView gtests; then the user gets the new ball (open_pbr glass, gold and subsurface, Storm and Cycles) and before/after shots of the light rotation before sign-off.

## Decisions

- 2026-12-29 (opus consultant, natron-executor-7) — Rotate the whole light rig through a parent Xform with Light Rotation and Light Tilt viewer knobs, written by a viewer drag as one undo step: rotating only the dome changes nothing without an Environment, and knobs make it saved and undoable. Generate the ball procedurally in ShaderViewScene.cpp with no .usda asset (no LFS; the lathe and sector helpers exist); only the CC BY 4.0 reference's feature list is used.
- 2026-12-29 (user) — Drag turns and tilts the lights (Light Rotation and Light Tilt); the lit ball always sits on the ground disc, no toggle; rename Environment Rotation to Light Rotation.
- 2026-12-30 (natron-executor-7) — All tasks committed as 0cdeafa7e9 on milestone/m1167-material-viewer-light-rotation-and-shader-ball, unbuilt (Gui TUs unchecked locally: moc). At Size 1 the ball is ~0.3 units tall (1 st unit per scene unit inside 0-1); framing still fills the swatch. The "flat shoulder" is a flat ring on top of the rim.
- 2026-12-30 (natron-executor-7) — Gate fixes: ball wall test skipped on-axis vertices (geometry was right); viewer move events round like the press (tilt was 1 px short); the light drag runs in draft mode like a slider drag (each move had aborted the render in flight); e17ef27560. Storm on llvmpipe still showed no frame during a 2 s drag: local probes show a lit Storm frame there costs 1.5-3 s for any edit, light or material, and a light edit already reaches Hydra as a transform-value change (preview layer is a lineage), so a lights sublayer would change nothing. Per the user's rule for this viewer (check real GPU, loosen on software GL), the software-GL Storm frame count is 0 (a05f83e20f); the real-GPU check rides the F67 cloud GPU bench that is owed before merge. Local host Storm gaps (~440 ms) exceed the 250 ms software-GL limit but the runner passed it (197.8 ms): host slowness, not re-gated on.
- 2026-12-30 (natron-executor-7) — User approved the F67 g3 screenshots (loaded graph names and layout, new shader ball, Cycles light drag before/after).
- 2026-12-30 (user) — Use the ASWF Standard Shader Ball itself instead of a generated look-alike: it is CC BY 4.0, so an attribution on the licence page is all it needs (supersedes the earlier "don't copy it exactly").
- 2026-12-30 (natron-executor-7) — F67 g5 fixes, 10e3e4ae3a (merged into integration/f67-uat1 as a3b7fa8102). Four GUI scripts segfaulted because the Implementation constructor parents a QMenu to ViewerGL, which sends ViewerGL::event a ChildAdded while _imp is still uninitialised, and the new lights-drag test read _imp->ms. Fixed by building _imp in the constructor body and having event() return early while _imp is null. The light-drag test's Storm "settled picture" was the stale pre-drag frame, so it now waits for the picture to change first. Storm on llvmpipe still stalls the main thread for 294-700 ms, inside QRhi::endFrame, in the swap queued behind Storm passes of the Standard Shader Ball, against the 250 ms software-Storm limit.
- 2026-12-30 (user) — The Storm main-thread stall check becomes a NOTE on software GL, as the frame-count check already is; the 100 ms limit on real GPUs is unchanged.
