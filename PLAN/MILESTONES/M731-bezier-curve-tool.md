# M731 - Bezier Curve Tool

Restore the Bezier mode hidden by M730 - Hide Bezier Mode and make Bezier curves usable: draw the control hull and handles, and add an interactive viewer tool to create and edit curves. F21 - Geometry Operators' UAT round 1 (user, 2026-12-03) found that Bezier curves showed no handles and were hard to create, so M730 hid the mode until this milestone. The milestone starts after F21 - Geometry Operators (landed) and F40 - 3D Viewer Tools are on main. It builds on F40's viewer tool bar and its node handle tool registration (`NodeViewerContext::registerHandleTool`).

Code references below are to `origin/feature/f40-3d-viewer-tools` for `Gui/Scene*`, `Gui/GeoDisplay.cpp` and `Gui/NodeViewerContext.*`, and to `origin/main` for `Engine/Nodes/Geometry/GeoCurve.*`, `GeoConvert.*` and `Engine/Geo/GeoBezier.*`. When F40 lands, re-check the line numbers on main. They are approximate and `SceneViewport.cpp` is about 21,000 lines.

## Scope

**In:**
- Restore M730's list: GeoCurve's "bezier" Type entry, Order shown again for Bezier, and the type range check in `GeoCurve::renderGeometry` widened. GeoConvert gets back its `polylineToBezier` menu entry and its direction range check. The Bezier sections of `GeoCurve.md` / `GeoConvert.md` return.
- Hull guides: the viewer's existing **Hulls** marker (F40's `eViewerMarkerHulls`, `Gui/GeoDisplay.cpp` ~798–806, which today draws only polygon and polyline hulls) draws a Bezier prim's control polygon.
- A testable curve-edit model (`Engine/Nodes/Geometry/GeoCurveEdit.{h,cpp}`). It parses GeoCurve's Coordinates for a given type, order and close flag, edits anchors and handles, and serialises back.
- A Curve Tool for GeoCurve in the 3D view, offered through F40's node handle tool, with states draw / edit:
  - In draw mode, a click adds a corner anchor and a press-drag pulls a smooth anchor with mirrored handles. Holding Ctrl during the drag freezes the incoming handle and moves only the outgoing one. Delete removes the last anchor. Clicking the first anchor closes the curve. Enter or Escape finishes.
  - In edit mode, drag anchors (their handles follow) and handles. A smooth anchor keeps its handles collinear; Ctrl held during a handle drag breaks them. Click a curve segment to insert an anchor there, keeping the shape. Click an anchor to select it. Delete removes the selected anchor. The `1` key makes the selected anchor a corner and `2` makes it smooth. Clicking an end anchor of an open curve resumes drawing from that end.
  - Points land on a construction plane: view-facing by default, or Ground (XZ), XY or YZ, chosen in the view's handle menu. The plane passes through the last placed anchor, or the world origin for the first. There is no snapping to geometry.
  - The overlay draws the curve preview, the anchors, the handles and their anchor↔handle lines. The Coordinates knob is written once per gesture at release, as one undo step through `applySceneStringEdit` (`Gui/SceneTransformTarget.h` ~238).
- The tool edits cubic Bezier (Order 4) curves fully. On Polyline and Polygon types it places, moves, inserts and deletes points without handles.
- An Xvfb GUI script with screenshots for UAT, and a UAT AppImage with its steps file.

**Out:**
- Snapping to geometry or the grid (M606 - Viewer Snapping's snapping is not wired into this tool).
- Non-cubic Bezier editing. With Order ≠ 4 the tool shows the hull and the curve but does not edit, and the tool button's tooltip says why.
- Multiple curves per GeoCurve node, branching, arcs, rounded corners, freehand sketching, curve orientation, and copy/paste of curves.
- NURBS (user, 2026-11-12: Bezier only).
- Following a transform downstream of GeoCurve: the tool draws and edits in GeoCurve's own coordinates, as F40's other node handles do with their own node's values.

**Edge cases:**
- Closed curves: anchor 0's incoming handle is the last control point (the wrap span). Mirroring, insert and delete across the wrap must keep the vertex count at a multiple of 3.
- One anchor placed: a Bezier needs 4 control points (2 anchors), so the first anchor only lives in the tool's preview. Coordinates is first written when the second anchor lands.
- Deleting down to one anchor writes an empty Coordinates string. The node then shows its usual empty-input result, and the tool returns to draw mode.
- GeoCurve's Points input connected: Coordinates is ignored, so the tool is disabled and its tooltip says the input supplies the points.
- Coordinates driven by an expression or link: the tool is read-only (it draws but does not edit), as `geoHandlePartReadOnly` makes F40's handles.
- A Coordinates string that does not parse, or has a vertex count that is invalid for the order: the tool shows nothing editable, and the node's own error stays as the message.
- Construction plane seen edge-on (`intersectPlane` fails): the press is ignored, with no point at infinity.
- Undo after a gesture restores the Coordinates text from before the gesture (one step per gesture), and the tool's selection is cleared if its anchor no longer exists.
- Enter is also F40's Node Handle Tool shortcut (`kShortcutIDActionViewer3DNodeHandleTool`). While the curve tool is drawing, Enter finishes the curve and is accepted there.
- Delete must be accepted by the view while the tool is active, so it never deletes graph nodes.

**Assumptions:**
- F40's node handle tool mechanism lands unchanged in structure: `NodeViewerContext::registerHandleTool` / the `handleTools()` map (~73–93), `SceneViewport::getHandleNode` (~17105), `drawsHandleOf` (~17111) and `SceneTransform::eToolNodeHandle`.
- The scene renderer draws overlays on its own sync thread (`drawOverlayPass` ~6105), so the tool hands it immutable snapshots, as `SceneOverlayLines` (`Gui/SceneStageEditor.h` ~46) does.

## Decisions

- 2026-12-03 (user, via M730) — Only the Bezier mode was removed in F21. This milestone restores it with a hull/handle display and an interactive viewer tool.
- 2026-12-04 — **Hulls marker draws the full control polygon; the tool draws anchor↔handle lines (planner).** The consultant's scoping said "hull segments (anchor↔handle lines)", but F40 has since added a Hulls marker that draws a polygon's or polyline's cage. A Bezier's cage is its control polygon, which matches the usual hull display for Bezier curves. The tool's own overlay shows the anchor↔handle tangent lines that editing needs.
- 2026-12-04 — **Gesture modifiers follow the mouse bindings (planner).** The consultant's scoping said "Alt breaks symmetry, Ctrl cusp". In the 3D view, Alt+LMB tumbles in the Maya and Houdini presets and Ctrl+LMB tumbles in the Nuke preset (`Gui/ActionShortcuts.cpp` ~736–800), so a modifier on the press cannot be a tool gesture. Instead, a plain click makes a corner anchor, a plain press-drag makes a smooth anchor, and Ctrl pressed *during* a drag breaks the handles. The `1` and `2` keys switch a selected anchor between corner and smooth. A plain click on a segment inserts. Presses that match a navigation binding go to navigation.
- 2026-12-04 — **Polyline and Polygon are edited too, without handles (planner).** The same model handles them at little cost, and a GeoCurve tool that ignores two of its three types would be odd. Revert to Bezier-only if the user objects.

## Phase 731.1: Restore Bezier and draw its hull

- [ ] M731.P1.T1 — Restore the Bezier mode in GeoCurve and GeoConvert
  - files: `Engine/Nodes/Geometry/GeoCurve.{h,cpp}`, `Engine/Nodes/Geometry/GeoConvert.{h,cpp}`, `Engine/Nodes/Geometry/docs/GeoCurve.md`, `Engine/Nodes/Geometry/docs/GeoConvert.md`, `Tests/GeoConvert_Test.cpp`, `Tests/gui/m727_geometry_panels.py` (only if it pins the menu entries)
  - approach:
    - GeoCurve:
      - In `GeoCurve::initializeKnobs` (~193), add `ChoiceOption("bezier", "Bezier", "A cubic or higher-order Bezier curve through control points: anchor, handle, handle, anchor, ...")` after Polyline, so the indices match `eGeoCurveTypeBezier`.
      - In `updateVisibility` (~243), show Order only when Type is Bezier: `order->setSecret(t != eGeoCurveTypeBezier)`.
      - In `renderGeometry` (~280), widen the range check to `eGeoCurveTypeBezier` and add "2 (Bezier)" to the error text.
      - Drop the "Not in the Type menu" comment on the enum (`GeoCurve.h`), and update `kNodeSpec.description` and the Coordinates tooltip to mention Bezier control points.
    - GeoConvert: add `ChoiceOption("polylineToBezier", "Polyline To Bezier", ...)` back to the Convert menu (`GeoConvert.cpp` ~128), and widen the direction range check (~219) and its error text.
    - Docs: restore the Bezier sections of both docs (see `git log -p` of PR #519 / d7c145edbe for the removed text) and add a line pointing to the Curve Tool, which P2.T3 documents.
  - verify: `GeoConvert_Test` passes. A new gtest `GeoCurve.BezierTypeIsOfferedAndBuilds` in `Tests/GeoConvert_Test.cpp` checks that GeoCurve's Type knob has an entry with id `bezier` at index 2, and that `GeoCurve::build` with type Bezier, order 4 and 7 points yields one `eGeoPrimitiveBezierCurve`. GeoConvert's Convert knob offers `polylineToBezier`. `grep -n "Not in the Type menu" Engine/Nodes/Geometry/GeoCurve.h` finds nothing.
  - size: M

- [ ] M731.P1.T2 — Hull guides for Bezier prims
  - files: `Gui/GeoDisplay.cpp`, `Tests/GeoDisplayMarkers_Test.cpp`
  - approach: in the marker collector's `primitive()` (~763), the Hulls branch (~797–806) accepts only `polygon || line`. Add `eGeoPrimitiveBezierCurve` with at least 2 vertices: push every vertex's point position in order and, for a closed curve (`bezierClosed` primitive attribute, see `GeoBezierCurve::closed()` in `Engine/Geo/GeoBezier.h`), the first point again. Then push the count, as polylines do. This draws the control polygon. Keep the `_ctx.drawn(eViewerMarkerHulls, selected, centre)` check and the selected bucket. Vertex and point markers already cover the control points.
  - verify: a new `GeoDisplayMarkersTest.BezierHullIsTheControlPolygon` in `Tests/GeoDisplayMarkers_Test.cpp` builds an open cubic Bezier (7 points) and a closed one (6 points) with `GeoDetailBuilder::appendBezierCurves`. With Hulls on, it collects through the same entry point the other cases use and expects one strip of 7 points for the open curve and one of 7 (6 + the first again) for the closed one. With Hulls off it expects no strip.
  - size: M

## Phase 731.2: Curve-edit model and viewer tool

- [ ] M731.P2.T1 — Curve-edit model with gtests
  - files: new `Engine/Nodes/Geometry/GeoCurveEdit.{h,cpp}` (globbed by `Engine/CMakeLists.txt`; it sits beside GeoCurve because it uses `GeoCurve::parseCoordinates`, and `Engine/Geo/` does not depend on nodes), new `Tests/GeoCurveEdit_Test.cpp`, `Tests/CMakeLists.txt`
  - approach:
    - `class GeoCurveEdit` holds anchors, each with `position` and, for Bezier, `in` / `out` handle positions, `hasIn` / `hasOut` flags (an open curve's ends have one handle each), and the curve's type, order and closed flag.
    - Loading: `static bool parse(const std::string& coordinates, GeoCurveTypeEnum, int order, bool closed, GeoCurveEdit*, std::string* error)`. It uses `GeoCurve::parseCoordinates` and checks the count with `geoBezierVertexCountValid`. Only order 4 can be edited (`editable()`); other orders still parse for drawing.
    - Saving: `std::string serialise() const` writes "x,y,z" terms separated by spaces, formatted with `std::to_chars` shortest round-trip, so parse→serialise→parse is exact. Control points are written in GeoCurve's vertex order: open `a0 o0 i1 a1 o1 ... i(n-1) a(n-1)`, closed `a0 o0 i1 a1 ... a(n-1) o(n-1) i0`, so anchor 0's in-handle is the last point.
    - Edits:
      - `appendAnchor(p)` adds a corner. Its handles sit a third of the way along the new segment, so the segment stays straight but the handles can be grabbed.
      - `setDragTangent(i, outHandle, breakIn)` mirrors the in-handle (same length, opposite direction) unless `breakIn`.
      - `moveAnchor(i, p)` moves the anchor with its handles.
      - `moveHandle(i, side, p, breakSymmetry)`: when the anchor is smooth (its handles collinear within 1e-6 rad) and the move does not break symmetry, the opposite handle rotates to stay collinear and keeps its length.
      - `insert(span, t)` splits the span by de Casteljau, so the shape is unchanged. Polylines insert a point on the segment.
      - `remove(i)` joins the neighbouring spans with the outer handles of the removed anchor's neighbours.
      - `close()` / `open()` and `prepend` / `append` add an anchor at either end.
      - `makeCorner(i)` puts the handles a third along the adjacent segments. `makeSmooth(i)` sets Catmull-Rom tangents from the neighbours, a third of the chord length each side.
      - Polyline and Polygon anchors have no handles, and those calls are no-ops for them.
    - Queries: `evaluate(span, t)` reuses `geoBezierEvaluate` (`Engine/Geo/GeoBezier.h` ~44), plus `spanCount()` and `nearestOnCurve(p)` (span, t, distance), for the tool's hit tests.
    - Guard the vertex-count rules for open and closed curves and the wrap span throughout.
  - verify: `Tests/GeoCurveEdit_Test.cpp` checks that:
    - parse→serialise round-trips an open curve and a closed curve exactly;
    - a 2-anchor append serialises 4 points that `GeoCurve::build` accepts;
    - a smooth anchor's opposite handle stays collinear after `moveHandle`, and breaking leaves it in place;
    - `insert` at t = 0.3 leaves 50 sampled points of the curve within 1e-9 of where they were;
    - `remove` keeps the count valid, including on a closed curve's anchor 0 (wrap);
    - `close()` on a 3-anchor open curve gives 9 control points whose last is anchor 0's in-handle;
    - order 5 parses but `editable()` is false.

    It uses only `EXPECT_*` / `ASSERT_*` from the bundled gtest: no `GTEST_SKIP`, and no `ASSERT_TRUE(ptr)`.
  - size: M

- [ ] M731.P2.T2 — Curve Tool in the 3D view
  - files: new `Gui/SceneCurveTool.{h,cpp}`, `Gui/SceneViewport.{h,cpp}`, `Gui/SceneGizmo.{h,cpp}`, `Gui/NodeViewerContext.cpp`, new `Gui/Resources/Icons/natron/handle-curve.svg`, `Gui/GuiResources.qrc`, `Gui/Resources/Icons/SOURCES.txt` (Gui sources are globbed by `Gui/CMakeLists.txt`)
  - approach:
    - **Plane intersection.** Move `intersectPlane` (`SceneGizmo.cpp` ~180, now in an anonymous namespace) into the `SceneGizmo` namespace and declare it in `SceneGizmo.h` beside `pickRay` (~118).
    - **Registration.**
      - In `handleTools()` (`NodeViewerContext.cpp` ~76), add a `PLUGINID_NATRON_GEOCURVE` entry labelled "Curve Tool", with icon `natron/handle-curve.svg` and tip "draws and edits the curve: click to add a corner, drag to pull smooth handles, click the first point to close, Enter to finish." Check whether `SceneToolBar` uses the entry's icon or its fixed `kNodeHandleIcon` (`SceneToolBar.cpp` ~54), and make it use the entry's icon.
      - The SVG follows the style of `handle-transform.svg`, and `SOURCES.txt` gets its line.
      - In `SceneViewport::drawsHandleOf` (~17111), return true for GeoCurve in the geometry context when its input 0 is not connected. GeoCurve offers no `getGeoNodeHandles`, so branch before that check.
    - **SceneCurveTool class.** It owns the GUI-thread state: the edited node, a `GeoCurveEdit` loaded from the knobs at each gesture start and whenever the knobs change (connect to the node's knob-changed signal), the mode (draw/edit), the selected anchor, the pending gesture, and the construction plane (enum View / Ground / XY / YZ).
    - **Input dispatch.** `SceneViewport` sends input to the tool while `getTransformTool() == SceneTransform::eToolNodeHandle` and the handle node is a GeoCurve:
      - `mousePressEvent` (~19000) goes to the tool before `beginHandleDrag`, only for a plain left press. Any press that matches a navigation binding keeps today's path. The same goes for `mouseMoveEvent` (~19088) and `mouseReleaseEvent` (~19160).
      - In `keyPressEvent` (~19961): Enter/Return and Escape finish drawing (Escape first cancels a drag in progress, restoring the preview). Delete/Backspace removes the last or selected anchor. `1` and `2` set a corner or smooth anchor. All of these keys are accepted.
    - **Hit tests.** They work in screen pixels through `SceneGizmo::project`: anchors and handles within 6 px, segments within 4 px using `nearestOnCurve` on samples. Handles are hit before anchors, and anchors before segments.
    - **Points.** A point is where `pickRay` meets the chosen plane, through the last anchor or the origin. The View plane's normal is the camera's view direction.
    - **Writing.** Drags update only the tool's preview. At release the tool calls `applySceneStringEdit(node, coordinatesKnob, textAtGestureStart, edit.serialise(), undoHistory, tr("Edit Curve"))`. The view's undo history is the one F40's component edits use (`SceneViewport.cpp` ~19601). A curve closed by clicking the first anchor also sets the Close knob in the same undo step, by writing both through one `UndoHistory` macro or a combined command. Check how `applySceneKnobEdits` groups and follow it.
    - **Overlay.** On every change, the tool publishes a `std::shared_ptr<const SceneCurveOverlay>` snapshot: the curve sampled at 16 points per span, anchor↔handle lines, anchors, handles, the selected and hovered indices, and the rubber-band preview from the last anchor to the pointer in draw mode. The renderer takes it under its existing state mutex, the way it takes `SceneOverlayLines` (~6137). A new `drawCurveTool(frustum, overlay)` beside `drawTransformHandles` (~4361, call site ~6167) draws it with depth test off. Anchors are square points and handles round points, the selected one highlighted in the handle highlight colour.
    - **Handle menu.** `SceneViewport::showHandleMenu` (~21002) gets a "Draw Plane" submenu (View, Ground (XZ), XY, YZ), shown only for the curve tool and kept for the session.
    - **Read-only and disabled states.** When the Coordinates knob has an expression or link, or the order is not 4, the overlay is drawn but presses fall through to selection. The tool button's tooltip says why, as F40's no-node tooltip does.
    - **Comments.** Code comments never name other applications.
  - verify: `tools/ci/local/syntax-check.py --root <worktree>` over the touched Gui files is clean. The behaviour is proven by P2.T3's GUI script.
  - size: L

- [ ] M731.P2.T3 — GUI script, docs and UAT material for the Curve Tool
  - files: new `Tests/gui/m731_curve_tool.py`, `Engine/Nodes/Geometry/docs/GeoCurve.md`, a UAT steps file `build/appimages/Natron-m731-bezier-curve-tool.md` written next to the UAT AppImage the PM packages
  - approach:
    - **Script setup.** Follow `Tests/gui/m604_geo_handles.py` (F40) for setup, mouse synthesis on the SceneViewport and knob reads. Create GeoCurve with Type Bezier, open its panel, show the 3D view, pick the node handle tool (the Enter shortcut) and set an orthographic top view, so points land predictably on the XZ ground plane.
    - **Checks:**
      - Three clicks and one press-drag give a Coordinates string that parses into 4 anchors. The dragged anchor's handles are mirrored.
      - Clicking the first anchor closes the curve (Close on, 12 control points).
      - Ctrl pressed mid-drag on a handle leaves the opposite handle in place.
      - A click on a segment inserts an anchor, and the sampled curve is unchanged within 1e-6.
      - Delete removes the selected anchor.
      - Each gesture is one undo step: undo restores the previous text exactly.
      - Enter finishes drawing, and the Node Handle Tool stays selected.
      - With Polyline, clicks add plain points.
      - With the input connected, the tool button is disabled.
      - Hulls marker on: screenshots of the open curve, the closed curve and a selected anchor with handles.
    - **Docs.** Add a "Curve Tool" section to `GeoCurve.md` covering gestures, keys, the Draw Plane menu, the cubic-only limit and the read-only cases. Name no other applications.
    - **UAT steps.** Write the UAT steps file (setup, numbered steps, expected results, "Round 2+" section) per the UAT-steps convention. It also covers the Hulls marker on a Bezier from GeoConvert Polyline To Bezier, which replaces F21's withdrawn "Bezier hull" UAT section.
  - verify: `m731_curve_tool.py` passes under Xvfb (`Tests/gui/run-gui-test.sh`) in the remote gate with `--gui`, and its screenshots are sent to the user. The steps file exists with the same basename as the UAT AppImage.
  - size: M

**Verification gate:** a remote release build is green. These ctest tests pass: `GeoCurveEdit_Test`, `GeoConvert_Test` (including `GeoCurve.BezierTypeIsOfferedAndBuilds`), `GeoBezier_Test` and `GeoDisplayMarkers_Test` (including `BezierHullIsTheControlPolygon`), plus the full suite. The remote gate with `--gui` runs `m731_curve_tool.py` and F40's `m602_viewer_toolbars.py`, `m603_combined_handle.py`, `m604_geo_handles.py` and `m605_geoedit_transforms.py` (the shared `SceneViewport` input paths) green. The screenshots of the drawn curve, its handles and the Bezier hull are approved by the user. A UAT AppImage with `Natron-m731-bezier-curve-tool.md` is accepted by the user.
