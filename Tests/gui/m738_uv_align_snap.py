"""Aligning, straightening and snapping UVs in the UV view.

Graph: GeoPrimitive card (4 x 4 faces) into GeoUVProject (orthographic, so the card's uvs fill the 0..1
tile as a 4 x 4 lattice of quarter-unit squares) into GeoUVEdit into Viewer1, which stays in UV mode
with GeoUVEdit's settings panel open. The view reports the cooked uv of every vertex through uvEditUVs()
and the edits GeoUVEdit holds through its edits parameter. Checks:
  - Align: with the six lattice points inside a box selected in Points mode, uvAlign("uMin") puts every
    selected vertex on the old smallest u and leaves the other vertices and every v alone, and one
    Edit > Undo restores the uvs; uvAlign("vCentre") puts the selected vertices on the middle v and leaves
    every u alone;
  - Align faces: with two face groups that share no uv selected, uvAlign("uMin") leaves each group's width
    and height unchanged and gives the groups the same left edge, and one undo restores the uvs;
  - Straighten: a face selection and a branching point selection are refused with a message and no edit;
    after a point of the middle row is dragged off it, the row's five points selected, uvStraighten(False)
    puts them on a line keeping the length of each of the row's edges, and uvStraighten(True) spaces them
    evenly along it;
  - Snap: with Snap on and the grid target at quarter units, a real drag of the translate handle ends with
    the dragged point on the grid and the view reporting the grid as the target it landed on; with Snap
    off the same drag lands off the grid and reports no target;
  - Operation buttons: closing GeoUVEdit's panel while in UV mode disables the toolbar's UV Align and UV
    Straighten, and opening it again enables them.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m738-uv-*.png) and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
QUIET_MS = 1500
STARTUP_TIMEOUT_S = 60.0
VIEW = "sceneViewControl"
SEGMENTS = 4
VERTICES = 4 * SEGMENTS * SEGMENTS
ORTHOGRAPHIC = 0
UV_TOLERANCE = 1e-3
RESTORE_TOLERANCE = 1e-5
LINE_TOLERANCE = 2e-3
GRID_SPACING = 0.25
BEND_UV = (0.07, 0.1)
SNAP_MISS_PIXELS = 4.
DRAG_STEPS = 12
PICK_TIMEOUT_S = 10.0
ALIGN_BOX = (0.2, 0.2, 0.8, 0.55)
ROW_BOX = (-0.05, 0.4, 1.05, 0.65)
ROW_V = 0.5
SNAP_TARGETS = ("grid", "pixel", "tileEdge", "point")

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    import NatronEngine

    _held = []

    def make(plugin, x, y, panel=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin, -1, None, props)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    card = make("GeoPrimitive", 0, 0)
    param(card, "type").setValue(0)
    param(card, "cardRows").setValue(SEGMENTS)
    param(card, "cardColumns").setValue(SEGMENTS)
    project = make("GeoUVProject", 0, 120)
    require(project.connectInput(0, card), "connect GeoUVProject")
    param(project, "projection").setValue(ORTHOGRAPHIC)
    edit = make("GeoUVEdit", 0, 240, True)
    require(edit.connectInput(0, project), "connect GeoUVEdit")
    edits_knob = param(edit, "edits")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 380)

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def call(name, *args):
        v = view()
        require(v is not None, "the scene view is up for " + name)
        method = getattr(v, name)
        return method(*args)

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def control():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        hold(tabs[0])
        top = tabs[0].findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == VIEW]
        return hold(found[0]) if found else None

    def pick_view(text):
        c = control()
        menu = c.menu() if c is not None else None
        require(menu is not None, "the view control has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the view control's menu has %s" % text)

    def key(k, modifiers=Qt.NoModifier):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def uv_ready():
        return (prop("natronSceneUVMode") is True and prop("natronSceneViewMode") == "uv"
                and prop("natronSceneUVPending") is False)

    def edit_panel():
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            try:
                if edit.getLabel() in [w.text() for w in panel.findChildren(QWidget) if hasattr(w, "text")]:
                    return panel
            except RuntimeError:
                continue
        return None

    def panel_open():
        return edit_panel() is not None

    def open_panel():
        app.selectNode(edit, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        if graphs:
            hold(graphs[0])
            QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")

    def operation_buttons():
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return []
        hold(tabs[0])
        found = [[w for w in tabs[0].findChildren(QWidget) if w.objectName() == name] for name in ("sceneUVAlign", "sceneUVStraighten")]
        return [hold(f[0]) for f in found if f and bar_of(f[0]) == "sceneTopBar"]

    def bar_of(w):
        """The object name of the viewer bar w sits in, or None."""
        while w is not None:
            if w.objectName() in ("sceneTopBar", "sceneToolBar"):
                return w.objectName()
            w = w.parentWidget()
        return None

    def operations_enabled(enabled):
        buttons = operation_buttons()
        return len(buttons) == 2 and all((not b.isHidden() and b.isEnabled()) == enabled for b in buttons)

    def mouse(kind, pos, button, buttons):
        v = view()
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))),
                                              button, buttons, Qt.NoModifier))

    def drag_path(points):
        """Presses at the first point, moves through the rest and releases on the last."""
        mouse(QEvent.MouseButtonPress, points[0], Qt.LeftButton, Qt.LeftButton)
        QApplication.processEvents()
        for p in points[1:]:
            mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()
        mouse(QEvent.MouseButtonRelease, points[-1], Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def pixel_of(handle):
        got = call("uvHandlePixel", handle)
        return QPointF(float(got[0]), float(got[1])) if got and len(got) == 2 else None

    def to_pixel(u, v):
        got = call("uvToPixel", u, v)
        return QPointF(float(got[0]), float(got[1]))

    def edits_text():
        return str(edits_knob.getValue())

    def cooked_uvs():
        """The uvs the view edits on, by vertex number; None for a vertex of no polygon."""
        got = call("uvEditUVs") or []
        return [(float(e[0]), float(e[1])) if e and len(e) == 2 else None for e in got]

    def complete(uvs):
        return len(uvs) == VERTICES and all(e is not None for e in uvs)

    def same_uvs(a, b, tolerance):
        if not complete(a) or not complete(b):
            return False
        return all(max(abs(x[0] - y[0]), abs(x[1] - y[1])) <= tolerance for x, y in zip(a, b))

    def inside(uv, box):
        return box[0] <= uv[0] <= box[2] and box[1] <= uv[1] <= box[3]

    def vertices_in(uvs, box):
        return [n for n, uv in enumerate(uvs) if uv is not None and inside(uv, box)]

    def worst_error(now, expected):
        """The largest distance of a cooked uv from its expected one, or None while the cooked uvs are incomplete."""
        if not complete(now):
            return None
        return max(max(abs(a[0] - b[0]), abs(a[1] - b[1])) for a, b in zip(now, expected))

    def edit_undo():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            report("NOTE undoing %r" % (a.text(),))
                            a.trigger()
                            QApplication.processEvents()
                            return True
        return False

    def pick_mode(shortcut, name):
        key(shortcut)
        return ("until", lambda: prop("natronGeoPickMode") == name, PICK_TIMEOUT_S)


    def pick_mode(shortcut, name):
        key(shortcut)
        return ("until", lambda: prop("natronGeoPickMode") == name, PICK_TIMEOUT_S)

    def message():
        return str(prop("natronSceneTransformMessage", ""))

    def row_points(uvs, row):
        """The distinct uv positions of the given vertices."""
        seen = {}
        for n in row:
            seen[(round(uvs[n][0] * 1000), round(uvs[n][1] * 1000))] = uvs[n]
        return list(seen.values())

    def line_error(points):
        """The largest distance of the points from the line through the two farthest apart."""
        best = max(((a, b) for a in points for b in points), key=lambda p: math.hypot(p[0][0] - p[1][0], p[0][1] - p[1][1]))
        (ax, ay), (bx, by) = best
        length = math.hypot(bx - ax, by - ay)
        if length < 1e-9:
            return None
        return max(abs((bx - ax) * (ay - p[1]) - (ax - p[0]) * (by - ay)) / length for p in points)

    def spacing_spread(points):
        """The difference between the largest and smallest gap between neighbours along the line."""
        best = max(((a, b) for a in points for b in points), key=lambda p: math.hypot(p[0][0] - p[1][0], p[0][1] - p[1][1]))
        (ax, ay), (bx, by) = best
        length = math.hypot(bx - ax, by - ay)
        along = sorted(((p[0] - ax) * (bx - ax) + (p[1] - ay) * (by - ay)) / length for p in points)
        gaps = [b - a for a, b in zip(along, along[1:])]
        return max(gaps) - min(gaps)

    def grid_miss(uv):
        return max(abs(c / GRID_SPACING - round(c / GRID_SPACING)) * GRID_SPACING for c in uv)

    def steps():
        require(viewer.connectInput(0, edit), "connect the Viewer to GeoUVEdit")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield settle()
        if not panel_open():
            open_panel()
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "GeoUVEdit's settings panel is open")
        pick_view("UV View")
        yield ("sleep", QUIET_MS)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        require(ok, "the UV view reads the layout (%r)" % (prop("natronSceneUVPending"),))
        yield settle()
        key(Qt.Key_F)
        yield settle()
        yield settle()

        section("Edited node")
        ok = yield ("until", lambda: prop("natronSceneUVEditNode") == edit.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the view names the node it edits (%r, expected %r)" % (prop("natronSceneUVEditNode"), edit.getScriptName()))
        initial = edits_text()
        ok = yield ("until", lambda: complete(cooked_uvs()), POLL_TIMEOUT_S)
        original = cooked_uvs()
        require(ok, "the view reads a uv for every one of the %d vertices (%d)" % (VERTICES, len(original)))
        ok = yield pick_mode(Qt.Key_F9, "points")
        check(ok, "F9 picks points (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvClearSelection"), "the selection is cleared")

        def restored():
            return same_uvs(cooked_uvs(), original, RESTORE_TOLERANCE) and edits_text() == initial

        def select_box(box):
            return call("uvSelectBox", box[0], box[1], box[2], box[3], "replace")

        section("Align")
        chosen = vertices_in(original, ALIGN_BOX)
        others = [n for n in range(VERTICES) if n not in chosen]
        check(select_box(ALIGN_BOX), "the box select is taken by the edited node")
        yield settle()
        check(int(prop("natronSceneUVMovedCount", 0)) == len(chosen),
              "the box moves the %d vertices at the lattice points inside it (%r)" % (len(chosen), prop("natronSceneUVMovedCount")))
        low = min(original[n][0] for n in chosen)
        expected = list(original)
        for n in chosen:
            expected[n] = (low, original[n][1])
        check(call("uvAlign", "uMin"), "uvAlign(uMin) is taken")

        def aligned_u():
            worst = worst_error(cooked_uvs(), expected)
            return worst is not None and worst <= UV_TOLERANCE

        ok = yield ("until", aligned_u, POLL_TIMEOUT_S)
        now = cooked_uvs()
        check(ok, "every selected u is the old minimum %.3f and every v is as before (worst error %r)" % (low, worst_error(now, expected)))
        check(complete(now) and all(abs(now[n][0] - low) <= UV_TOLERANCE for n in chosen), "the selected vertices share one u")
        check(complete(now) and all(max(abs(now[n][0] - original[n][0]), abs(now[n][1] - original[n][1])) <= RESTORE_TOLERANCE for n in others),
              "the unselected vertices did not move")
        yield settle()
        shot("m738-uv-align.png")
        check(edit_undo(), "Edit > Undo is available after the align")
        ok = yield ("until", restored, POLL_TIMEOUT_S)
        check(ok, "one undo restores the uvs and the edits from before the align")
        check(select_box(ALIGN_BOX), "the box select is taken again")
        yield settle()
        mid = (min(original[n][1] for n in chosen) + max(original[n][1] for n in chosen)) / 2.
        expected = list(original)
        for n in chosen:
            expected[n] = (original[n][0], mid)
        check(call("uvAlign", "vCentre"), "uvAlign(vCentre) is taken")

        def centred_v():
            worst = worst_error(cooked_uvs(), expected)
            return worst is not None and worst <= UV_TOLERANCE

        ok = yield ("until", centred_v, POLL_TIMEOUT_S)
        check(ok, "every selected v is the middle %.3f and every u is as before (worst error %r)" % (mid, worst_error(cooked_uvs(), expected)))
        check(not call("uvAlign", "diagonal"), "an unknown align mode is refused")
        check(edit_undo(), "Edit > Undo is available after the second align")
        ok = yield ("until", restored, POLL_TIMEOUT_S)
        check(ok, "one undo restores the uvs and the edits from before the second align")
        check(call("uvClearSelection"), "the selection is cleared")

        section("Align faces")
        ok = yield pick_mode(Qt.Key_F11, "primitives")
        check(ok, "F11 picks primitives for the face align (%r)" % (prop("natronGeoPickMode"),))
        # Two groups that share no uv: the 2 x 2 faces at the lower left and the 1 x 2 faces at the right edge.
        group_boxes = ((-0.01, -0.01, 0.51, 0.51), (0.74, 0.49, 1.01, 1.01))
        first = vertices_in(original, group_boxes[0])
        second = vertices_in(original, group_boxes[1])
        check(call("uvSelectBox", 0.02, 0.02, 0.48, 0.48, "replace"), "the first face group is selected")
        check(call("uvSelectBox", 0.77, 0.52, 0.98, 0.98, "add"), "the second face group is added")
        yield settle()
        check(prop("natronSceneUVSelectionType") == "faces", "the selection is of faces (%r)" % (prop("natronSceneUVSelectionType"),))

        def extent(uvs, group, axis):
            values = [uvs[n][axis] for n in group]
            return min(values), max(values)

        check(call("uvAlign", "uMin"), "uvAlign(uMin) is taken on the faces")

        def faces_aligned():
            now = cooked_uvs()
            return complete(now) and abs(extent(now, second, 0)[0] - extent(original, first, 0)[0]) <= UV_TOLERANCE

        ok = yield ("until", faces_aligned, POLL_TIMEOUT_S)
        now = cooked_uvs()
        check(ok, "the two face groups share a left edge")
        if complete(now):
            for name, group in (("first", first), ("second", second)):
                for axis, label in ((0, "width"), (1, "height")):
                    before = extent(original, group, axis)
                    after = extent(now, group, axis)
                    check(abs((after[1] - after[0]) - (before[1] - before[0])) <= UV_TOLERANCE,
                          "the %s group keeps its %s (%.3f, was %.3f)" % (name, label, after[1] - after[0], before[1] - before[0]))
            check(abs(extent(now, first, 1)[0] - extent(original, first, 1)[0]) <= UV_TOLERANCE
                  and abs(extent(now, second, 1)[0] - extent(original, second, 1)[0]) <= UV_TOLERANCE,
                  "aligning in u leaves every v alone")
        check(edit_undo(), "Edit > Undo is available after the face align")
        ok = yield ("until", restored, POLL_TIMEOUT_S)
        check(ok, "one undo restores the uvs and the edits from before the face align")
        check(call("uvClearSelection"), "the selection is cleared")

        section("Straighten")
        ok = yield pick_mode(Qt.Key_F11, "primitives")
        check(ok, "F11 picks primitives (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvSelectBox", 0.02, 0.02, 0.48, 0.48, "replace"), "the face select is taken by the edited node")
        yield settle()
        check(prop("natronSceneUVSelectionType") == "faces", "the selection is of faces (%r)" % (prop("natronSceneUVSelectionType"),))
        check(not call("uvStraighten", False), "a face selection is refused")
        check("Straighten" in message(), "the refusal says why (%r)" % (message(),))
        yield settle()
        check(edits_text() == initial and same_uvs(cooked_uvs(), original, RESTORE_TOLERANCE), "the refused straighten changed nothing")
        ok = yield pick_mode(Qt.Key_F9, "points")
        check(ok, "F9 picks points again (%r)" % (prop("natronGeoPickMode"),))
        check(call("uvClearSelection"), "the selection is cleared")
        cross = [(0.5, 0.5), (0.25, 0.5), (0.75, 0.5), (0.5, 0.25), (0.5, 0.75)]
        mode = "replace"
        for u, v in cross:
            call("uvSelectAt", u, v, mode)
            mode = "add"
        yield settle()
        check(int(prop("natronSceneUVSelectionCount", 0)) == len(cross),
              "the cross selects %d points (%r)" % (len(cross), prop("natronSceneUVSelectionCount")))
        check(not call("uvStraighten", False), "a branching selection is refused")
        check("branch" in message().lower(), "the refusal names the branching (%r)" % (message(),))
        yield settle()
        check(edits_text() == initial and same_uvs(cooked_uvs(), original, RESTORE_TOLERANCE), "the refused straighten changed nothing again")
        check(call("uvClearSelection"), "the selection is cleared")

        row = [n for n in range(VERTICES) if abs(original[n][1] - ROW_V) < RESTORE_TOLERANCE]
        bent_vertices = [n for n in row if abs(original[n][0] - 0.5) < RESTORE_TOLERANCE]
        require(len(row) == 4 * (SEGMENTS + 1) - 4 and bent_vertices, "the middle row's vertices are found (%d)" % (len(row),))
        check(call("uvSelectAt", 0.5, ROW_V, "replace"), "the middle point is selected")
        yield settle()
        start = pixel_of("translate")
        require(start is not None, "the translate handle has a pixel")
        pivot = prop("natronSceneUVHandlePivot")
        pivot_uv = (float(pivot[0]), float(pivot[1]))
        offset = to_pixel(pivot_uv[0] + BEND_UV[0], pivot_uv[1] + BEND_UV[1]) - to_pixel(*pivot_uv)
        drag_path([start + offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)])

        def bent():
            now = cooked_uvs()
            return complete(now) and all(abs(now[n][0] - original[n][0] - BEND_UV[0]) <= UV_TOLERANCE
                                         and abs(now[n][1] - original[n][1] - BEND_UV[1]) <= UV_TOLERANCE
                                         for n in bent_vertices)

        ok = yield ("until", bent, POLL_TIMEOUT_S)
        check(ok, "dragging the middle point bends the row")
        yield settle()
        bent_uvs = cooked_uvs()
        check(call("uvClearSelection"), "the selection is cleared")
        check(select_box(ROW_BOX), "the box select takes the row")
        yield settle()
        check(len(row_points(bent_uvs, row)) == SEGMENTS + 1, "the row holds %d distinct points" % (SEGMENTS + 1,))
        bent_error = line_error(row_points(bent_uvs, row))
        check(bent_error is not None and bent_error > 10 * LINE_TOLERANCE, "the bent row is not on a line (%r)" % (bent_error,))
        before_straight = edits_text()
        check(call("uvStraighten", False), "uvStraighten(False) is taken")

        def straight():
            now = cooked_uvs()
            if not complete(now) or same_uvs(now, bent_uvs, UV_TOLERANCE):
                return False
            error = line_error(row_points(now, row))
            return error is not None and error <= LINE_TOLERANCE

        ok = yield ("until", straight, POLL_TIMEOUT_S)
        now = cooked_uvs()
        check(ok, "the row's points are collinear (%r)" % (line_error(row_points(now, row)) if complete(now) else None,))
        check(edits_text() != before_straight, "straightening wrote an edit")
        check(complete(now) and spacing_spread(row_points(now, row)) > 10 * LINE_TOLERANCE,
              "the straightened row is not yet evenly spaced (spread %r)" % (spacing_spread(row_points(now, row)) if complete(now) else None,))
        by_u = {}
        for n in row:
            by_u.setdefault(round(original[n][0] * 1000), n)
        chain = [by_u[k] for k in sorted(by_u)]
        if complete(now) and len(chain) == SEGMENTS + 1:
            bent_lengths = [math.hypot(bent_uvs[b][0] - bent_uvs[a][0], bent_uvs[b][1] - bent_uvs[a][1]) for a, b in zip(chain, chain[1:])]
            now_lengths = [math.hypot(now[b][0] - now[a][0], now[b][1] - now[a][1]) for a, b in zip(chain, chain[1:])]
            worst = max(abs(x - y) for x, y in zip(bent_lengths, now_lengths))
        else:
            worst = None
        check(worst is not None and worst <= LINE_TOLERANCE,
              "the straightened row keeps the bent row's edge lengths (off by %r)" % (worst,))
        straight_uvs = now
        check(call("uvStraighten", True), "uvStraighten(True) is taken")

        def even():
            now = cooked_uvs()
            if not complete(now) or same_uvs(now, straight_uvs, UV_TOLERANCE):
                return False
            points = row_points(now, row)
            error = line_error(points)
            return error is not None and error <= LINE_TOLERANCE and spacing_spread(points) <= LINE_TOLERANCE

        ok = yield ("until", even, POLL_TIMEOUT_S)
        now = cooked_uvs()
        points = row_points(now, row) if complete(now) else []
        check(ok, "the row's points are collinear and evenly spaced (line %r, spread %r)"
              % (line_error(points) if points else None, spacing_spread(points) if points else None))
        check(len(points) == SEGMENTS + 1, "the row still holds %d distinct points (%d)" % (SEGMENTS + 1, len(points)))
        yield settle()
        shot("m738-uv-straighten.png")
        check(edit_undo(), "Edit > Undo is available after the even straighten")
        ok = yield ("until", lambda: same_uvs(cooked_uvs(), straight_uvs, RESTORE_TOLERANCE), POLL_TIMEOUT_S)
        check(ok, "one undo takes back the even straighten")
        check(edit_undo(), "Edit > Undo is available after the straighten")
        ok = yield ("until", lambda: same_uvs(cooked_uvs(), bent_uvs, RESTORE_TOLERANCE), POLL_TIMEOUT_S)
        check(ok, "one undo takes back the straighten")
        check(edit_undo(), "Edit > Undo is available after the bend")
        ok = yield ("until", restored, POLL_TIMEOUT_S)
        check(ok, "one undo takes back the bend, leaving the uvs from the start")
        check(call("uvClearSelection"), "the selection is cleared")

        section("Snap")
        was_snap = bool(prop("natronSceneSnap", False))
        was_targets = [str(t) for t in prop("natronSceneUVSnapTargets", [])]
        was_spacing = float(prop("natronSceneUVSnapGridSpacing", GRID_SPACING))
        try:
            call("setSnap", True)
            for target in SNAP_TARGETS:
                check(call("setUVSnapTarget", target, target == "grid"), "the %s snap target is set" % (target,))
            check(not call("setUVSnapTarget", "diagonal", True), "an unknown snap target is refused")
            call("setUVSnapGridSpacing", GRID_SPACING)
            yield settle()
            check(prop("natronSceneSnap") is True, "Snap is on (%r)" % (prop("natronSceneSnap"),))
            check([str(t) for t in prop("natronSceneUVSnapTargets", [])] == ["grid"],
                  "the grid is the one snap target (%r)" % (prop("natronSceneUVSnapTargets"),))
            check(abs(float(prop("natronSceneUVSnapGridSpacing", 0.)) - GRID_SPACING) < 1e-9,
                  "the grid spacing is %.2f (%r)" % (GRID_SPACING, prop("natronSceneUVSnapGridSpacing")))

            source = (0.25, 0.25)
            goal = (0.5, 0.5)
            tracked = [n for n in range(VERTICES) if abs(original[n][0] - source[0]) < RESTORE_TOLERANCE
                       and abs(original[n][1] - source[1]) < RESTORE_TOLERANCE]
            require(tracked, "the vertices of the dragged point are found")
            check(call("uvSelectAt", source[0], source[1], "replace"), "the point to drag is selected")
            yield settle()
            start = pixel_of("translate")
            require(start is not None, "the translate handle has a pixel")
            pivot = prop("natronSceneUVHandlePivot")
            pivot_px = to_pixel(float(pivot[0]), float(pivot[1]))
            miss = QPointF(SNAP_MISS_PIXELS, SNAP_MISS_PIXELS)
            offset = to_pixel(*goal) + miss - pivot_px
            path = [start + offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)]

            def hold_drag():
                mouse(QEvent.MouseButtonPress, path[0], Qt.LeftButton, Qt.LeftButton)
                QApplication.processEvents()
                for p in path[1:]:
                    mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton)
                    QApplication.processEvents()

            def release():
                mouse(QEvent.MouseButtonRelease, path[-1], Qt.LeftButton, Qt.NoButton)
                QApplication.processEvents()

            def moved():
                now = cooked_uvs()
                return complete(now) and max(abs(now[n][0] - original[n][0]) + abs(now[n][1] - original[n][1]) for n in tracked) > UV_TOLERANCE

            hold_drag()
            snapped = [str(t) for t in prop("natronSceneUVSnapped", [])]
            check("grid" in snapped, "the view reports the grid as the target the drag landed on (%r)" % (snapped,))
            release()
            ok = yield ("until", lambda: moved() and grid_miss(cooked_uvs()[tracked[0]]) <= UV_TOLERANCE, POLL_TIMEOUT_S)
            now = cooked_uvs()
            landed = now[tracked[0]] if complete(now) else None
            check(ok, "the dragged point lands on a multiple of %.2f (%r)" % (GRID_SPACING, landed))
            check(landed is not None and abs(landed[0] - goal[0]) <= UV_TOLERANCE and abs(landed[1] - goal[1]) <= UV_TOLERANCE,
                  "it lands on the grid point beside where the pointer ended (%r, expected %r)" % (landed, goal))
            check(complete(now) and all(max(abs(now[n][0] - now[tracked[0]][0]), abs(now[n][1] - now[tracked[0]][1])) <= UV_TOLERANCE
                                        for n in tracked), "the vertices of the point move together")
            yield settle()
            shot("m738-uv-snap.png")
            check(edit_undo(), "Edit > Undo is available after the snapped drag")
            ok = yield ("until", restored, POLL_TIMEOUT_S)
            check(ok, "one undo restores the uvs from before the snapped drag")

            section("Snap off")
            call("setSnap", False)
            yield settle()
            check(prop("natronSceneSnap") is False, "Snap is off (%r)" % (prop("natronSceneSnap"),))
            hold_drag()
            check(not [str(t) for t in prop("natronSceneUVSnapped", [])], "no snap target is reported (%r)" % (prop("natronSceneUVSnapped"),))
            release()
            ok = yield ("until", moved, POLL_TIMEOUT_S)
            yield settle()
            now = cooked_uvs()
            landed = now[tracked[0]] if complete(now) else None
            check(ok and landed is not None, "the unsnapped drag moves the point (%r)" % (landed,))
            check(landed is not None and grid_miss(landed) > UV_TOLERANCE,
                  "the point does not land on the grid (%r, off by %r)" % (landed, grid_miss(landed) if landed else None))
            check(edit_undo(), "Edit > Undo is available after the unsnapped drag")
            ok = yield ("until", restored, POLL_TIMEOUT_S)
            check(ok, "one undo restores the uvs from before the unsnapped drag")
        finally:
            call("setSnap", was_snap)
            for target in SNAP_TARGETS:
                call("setUVSnapTarget", target, target in was_targets)
            call("setUVSnapGridSpacing", was_spacing)

        section("Operation buttons")
        ok = yield ("until", lambda: operations_enabled(True), POLL_TIMEOUT_S)
        check(ok, "UV Align and UV Straighten are enabled with GeoUVEdit's panel open")
        panel = edit_panel()
        require(panel is not None, "GeoUVEdit's settings panel is open")
        QMetaObject.invokeMethod(panel, "closePanel")
        ok = yield ("until", lambda: not panel_open(), POLL_TIMEOUT_S)
        require(ok, "GeoUVEdit's settings panel closes")
        check(prop("natronSceneUVMode") is True, "the view stays in UV mode")
        ok = yield ("until", lambda: operations_enabled(False), POLL_TIMEOUT_S)
        check(ok, "closing the panel in UV mode disables UV Align and UV Straighten")
        open_panel()
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "GeoUVEdit's settings panel opens again")
        ok = yield ("until", lambda: operations_enabled(True), POLL_TIMEOUT_S)
        check(ok, "opening the panel in UV mode enables UV Align and UV Straighten")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
