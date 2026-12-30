"""Pinning vertices of a flattened island in the UV view and dragging a pin.

Graph: GeoPrimitive cylinder (no caps) into GeoUVFlatten (Preserve Seams on, so the tube stays one
island cut along its seam) into Viewer1, which goes to UV mode with GeoUVFlatten's settings panel open.
The view lists the pins it draws as natronSceneUVPins ([row, primitive, place in the polygon, vertex
number, cooked u, cooked v, asked u, asked v] each) and the cooked uv of every vertex through
uvPinVertexUVs(). Checks:
  - the view reports the GeoUVFlatten whose pins it edits, and no pin to begin with;
  - a real click on a vertex pins it at its cooked uv, and uvPinAt pins a second, far vertex;
  - a real mouse drag of the first pin by a known pixel offset moves its target by the matching uv
    offset in one undo step; once the re-cook lands, the pinned vertex's cooked uv is the drop
    position, the other pin stays put and the other vertices moved;
  - Edit > Undo takes back the drag and the uvs return to those from before it;
  - Delete with the pointer on a pin removes that pin only;
  - a press on an unpinned vertex and a drag pin it and move it, and one undo takes back both;
    Escape during such a drag takes back the new pin too;
  - with Enable Pins off the view edits and draws no pins, and a click on a vertex adds none;
  - in the 3D view the remaining pin is drawn as a marker on the mesh.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (m737-uv-pins-*.png) and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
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
CYLINDER = 4
ROWS = 3
COLUMNS = 12
DRAG_UV = (0.12, 0.06)
DROP_TOLERANCE = 1e-3
MOVED_TOLERANCE = 1e-4
RESTORE_TOLERANCE = 1e-5
DRAG_STEPS = 12

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent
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

    tube = make("GeoPrimitive", 0, 0)
    param(tube, "type").setValue(CYLINDER)
    param(tube, "cylinderRows").setValue(ROWS)
    param(tube, "cylinderColumns").setValue(COLUMNS)
    param(tube, "cylinderTopCap").setValue(False)
    param(tube, "cylinderBottomCap").setValue(False)
    flatten = make("GeoUVFlatten", 0, 140, True)
    require(flatten.connectInput(0, tube), "connect GeoUVFlatten")
    param(flatten, "preserveSeams").setValue(True)
    param(flatten, "enablePins").setValue(True)
    pins_knob = param(flatten, "pins")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 280)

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

    def panel_open():
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            try:
                if flatten.getLabel() in [w.text() for w in panel.findChildren(QWidget) if hasattr(w, "text")]:
                    return True
            except RuntimeError:
                continue
        return False

    def mouse(kind, pos, button, buttons):
        v = view()
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))),
                                              button, buttons, Qt.NoModifier))

    def click(pos):
        mouse(QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        QApplication.processEvents()
        mouse(QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def drag_path(points):
        """Presses at the first point, moves through the rest and releases on the last."""
        mouse(QEvent.MouseButtonPress, points[0], Qt.LeftButton, Qt.LeftButton)
        QApplication.processEvents()
        for p in points[1:]:
            mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()
        mouse(QEvent.MouseButtonRelease, points[-1], Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def to_pixel(u, v):
        got = call("uvToPixel", u, v)
        return QPointF(float(got[0]), float(got[1]))

    def pin_pixel(row):
        got = call("uvPinPixel", row)
        return QPointF(float(got[0]), float(got[1])) if got and len(got) == 2 else None

    def pins():
        call("uvPinPixel", -1)
        return [[float(x) for x in p] for p in prop("natronSceneUVPins", [])]

    def pin_of_row(row):
        found = [p for p in pins() if int(p[0]) == row]
        return found[0] if found else None

    def vertex_uvs():
        flat = call("uvPinVertexUVs")
        out = []
        for i in range(0, len(flat) - 1, 2):
            u, v = flat[i], flat[i + 1]
            out.append(None if u is None or v is None else (float(u), float(v)))
        return out

    def idle():
        return not call("uvPinsBusy") and prop("natronSceneUVPinDragging") is False

    def pins_text():
        return str(pins_knob.getValue())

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

    def same_uvs(a, b, tolerance):
        if len(a) != len(b) or not a:
            return False
        for x, y in zip(a, b):
            if (x is None) != (y is None):
                return False
            if x is not None and max(abs(x[0] - y[0]), abs(x[1] - y[1])) > tolerance:
                return False
        return True

    def steps():
        require(viewer.connectInput(0, flatten), "connect the Viewer to GeoUVFlatten")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        yield settle()
        if not panel_open():
            app.selectNode(flatten, True)
            graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
            if graphs:
                hold(graphs[0])
                QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "GeoUVFlatten's settings panel is open")
        pick_view("UV View")
        yield ("sleep", QUIET_MS)
        ok = yield ("until", uv_ready, POLL_TIMEOUT_S)
        require(ok, "the UV view reads the layout (%r)" % (prop("natronSceneUVPending"),))
        yield settle()
        key(Qt.Key_F)
        yield settle()
        yield settle()

        section("Pinned node")
        ok = yield ("until", lambda: prop("natronSceneUVPinNode") == flatten.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the view names the node whose pins it edits (%r, expected %r)" % (prop("natronSceneUVPinNode"), flatten.getScriptName()))
        check(not pins(), "no pin is held to begin with (%r)" % (pins(),))
        ok = yield ("until", lambda: len(vertex_uvs()) > 0, POLL_TIMEOUT_S)
        initial = vertex_uvs()
        known = [(n, uv) for n, uv in enumerate(initial) if uv is not None]
        require(len(known) > 4, "the view lists the vertex uvs (%d)" % (len(known),))
        first = min(known, key=lambda e: e[1][0] + e[1][1])
        second = max(known, key=lambda e: e[1][0] + e[1][1])
        report("NOTE pinning vertex %d at %r and vertex %d at %r" % (first[0], first[1], second[0], second[1]))

        section("Pin")
        click(to_pixel(*first[1]))
        ok = yield ("until", lambda: len(pins()) == 1 and idle(), POLL_TIMEOUT_S)
        check(ok, "a click on a vertex pins it (%r)" % (pins(),))
        pin_a = pins()[0] if pins() else None
        require(pin_a is not None, "the first pin exists")
        check(abs(pin_a[6] - first[1][0]) < DROP_TOLERANCE and abs(pin_a[7] - first[1][1]) < DROP_TOLERANCE,
              "the first pin is placed at its vertex's uv (%r, expected %r)" % (pin_a[6:8], first[1]))
        row_a = int(pin_a[0])

        def pin_landed(row):
            p = pin_of_row(row)
            return p is not None and abs(p[4] - p[6]) < DROP_TOLERANCE and abs(p[5] - p[7]) < DROP_TOLERANCE

        ok = yield ("until", lambda: idle() and pin_landed(row_a), POLL_TIMEOUT_S)
        check(ok, "the first pinned vertex's cooked uv is its pin (%r)" % (pin_of_row(row_a),))
        # One pin only places its island, so the far vertex is looked up again where it now is.
        far = vertex_uvs()[second[0]]
        require(far is not None, "the far vertex has a uv")
        check(call("uvPinAt", far[0], far[1]), "uvPinAt pins the far vertex")
        ok = yield ("until", lambda: len(pins()) == 2 and idle(), POLL_TIMEOUT_S)
        check(ok, "two pins are held (%r)" % (pins(),))
        rows = [int(p[0]) for p in pins() if int(p[0]) != row_a]
        require(len(rows) == 1, "the second pin has its own row")
        row_b = rows[0]
        ok = yield ("until", lambda: idle() and pin_landed(row_a) and pin_landed(row_b), POLL_TIMEOUT_S)
        check(ok, "both pinned vertices sit on their pins (%r)" % (pins(),))
        pin_a = pin_of_row(row_a)
        pin_b = pin_of_row(row_b)
        yield settle()
        shot("m737-uv-pins-before.png")

        section("Drag")
        before = vertex_uvs()
        before_text = pins_text()
        start = pin_pixel(row_a)
        require(start is not None, "the first pin has a pixel")
        a_uv = (pin_a[4], pin_a[5])
        offset = to_pixel(a_uv[0] + DRAG_UV[0], a_uv[1] + DRAG_UV[1]) - to_pixel(*a_uv)
        drag_path([start + offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)])
        ok = yield ("until", idle, POLL_TIMEOUT_S)
        check(ok, "the drag ends and its last solve is written")
        moved = pin_of_row(row_a)
        require(moved is not None, "the dragged pin is still listed")
        drop = (moved[6], moved[7])
        check(abs(drop[0] - a_uv[0] - DRAG_UV[0]) < DROP_TOLERANCE and abs(drop[1] - a_uv[1] - DRAG_UV[1]) < DROP_TOLERANCE,
              "the pin's target moved by the dragged offset (%r from %r)" % (drop, a_uv))

        def landed():
            p = pin_of_row(row_a)
            return p is not None and abs(p[4] - drop[0]) < DROP_TOLERANCE and abs(p[5] - drop[1]) < DROP_TOLERANCE

        ok = yield ("until", landed, POLL_TIMEOUT_S)
        check(ok, "the pinned vertex's cooked uv is the drop position (%r, expected %r)" % (pin_of_row(row_a), drop))
        after = vertex_uvs()
        pinned = int(moved[3])
        check(after[pinned] is not None and abs(after[pinned][0] - drop[0]) < DROP_TOLERANCE and abs(after[pinned][1] - drop[1]) < DROP_TOLERANCE,
              "the pinned vertex's uv attribute is the drop position (%r)" % (after[pinned] if pinned < len(after) else None,))
        other = pin_of_row(row_b)
        check(other is not None and abs(other[4] - pin_b[6]) < DROP_TOLERANCE and abs(other[5] - pin_b[7]) < DROP_TOLERANCE,
              "the other pin stays put (%r)" % (other,))
        changed = sum(1 for n, (x, y) in enumerate(zip(before, after))
                      if x is not None and y is not None and n != pinned and math.hypot(x[0] - y[0], x[1] - y[1]) > MOVED_TOLERANCE)
        check(changed > len(known) // 2, "the other vertices moved with the pin (%d of %d)" % (changed, len(known)))
        yield settle()
        shot("m737-uv-pins-after.png")

        section("Undo")
        check(edit_undo(), "Edit > Undo is available after the drag")
        ok = yield ("until", lambda: pins_text() == before_text, POLL_TIMEOUT_S)
        check(ok, "one undo restores the pins from before the drag (%r)" % (pins_text(),))
        ok = yield ("until", lambda: idle() and same_uvs(vertex_uvs(), before, RESTORE_TOLERANCE), POLL_TIMEOUT_S)
        check(ok, "the uvs return to those from before the drag")

        section("Delete")
        target = pin_pixel(row_b)
        require(target is not None, "the second pin has a pixel")
        click(target)
        ok = yield ("until", lambda: int(prop("natronSceneUVPinSelected", -1)) == row_b and idle(), POLL_TIMEOUT_S)
        check(ok, "a click on a pin selects it (%r)" % (prop("natronSceneUVPinSelected"),))
        check(pins_text() == before_text, "a click without a move leaves the pins as they were")
        QCursor.setPos(view().mapToGlobal(target.toPoint()))
        QApplication.processEvents()
        key(Qt.Key_Delete)
        ok = yield ("until", lambda: len(pins()) == 1 and idle(), POLL_TIMEOUT_S)
        check(ok, "Delete removes one pin (%r)" % (pins(),))
        left = pins()
        check(len(left) == 1 and int(left[0][3]) == int(pin_a[3]), "the pin left is the first one (%r)" % (left,))

        section("Press and drag a new pin")
        one_pin_text = pins_text()
        one_pin_uvs = vertex_uvs()
        anchor = pins()[0]
        candidates = [(n, uv) for n, uv in enumerate(vertex_uvs()) if uv is not None and n != int(anchor[3])]
        require(candidates, "an unpinned vertex has a uv")
        fresh = max(candidates, key=lambda e: math.hypot(e[1][0] - anchor[4], e[1][1] - anchor[5]))
        fresh_at = to_pixel(*fresh[1])
        fresh_offset = to_pixel(fresh[1][0] + DRAG_UV[0], fresh[1][1] + DRAG_UV[1]) - fresh_at
        fresh_path = [fresh_at + fresh_offset * (float(i) / DRAG_STEPS) for i in range(DRAG_STEPS + 1)]
        drag_path(fresh_path)
        ok = yield ("until", lambda: len(pins()) == 2 and idle(), POLL_TIMEOUT_S)
        check(ok, "a press on an unpinned vertex and a drag pin it (%r)" % (pins(),))
        added = [p for p in pins() if int(p[3]) != int(anchor[3])]
        check(len(added) == 1 and abs(added[0][6] - fresh[1][0] - DRAG_UV[0]) < DROP_TOLERANCE
              and abs(added[0][7] - fresh[1][1] - DRAG_UV[1]) < DROP_TOLERANCE,
              "the new pin's target is where the drag ended (%r from %r)" % (added, fresh[1]))
        check(edit_undo(), "Edit > Undo is available after the press and drag")
        ok = yield ("until", lambda: pins_text() == one_pin_text and idle(), POLL_TIMEOUT_S)
        check(ok, "one undo takes back both the new pin and its move (%r)" % (pins_text(),))
        # The next press aims at the vertex's uv from before the drag, so the view must show that layout again.
        ok = yield ("until", lambda: idle() and same_uvs(vertex_uvs(), one_pin_uvs, RESTORE_TOLERANCE), POLL_TIMEOUT_S)
        check(ok, "the uvs return to those from before the press and drag")

        section("Escape")
        mouse(QEvent.MouseButtonPress, fresh_path[0], Qt.LeftButton, Qt.LeftButton)
        QApplication.processEvents()
        for p in fresh_path[1:]:
            mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()
        check(pins_text() != one_pin_text, "the press on an unpinned vertex wrote a pin (%r)" % (pins_text(),))
        key(Qt.Key_Escape)
        mouse(QEvent.MouseButtonRelease, fresh_path[-1], Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        ok = yield ("until", lambda: pins_text() == one_pin_text and idle(), POLL_TIMEOUT_S)
        check(ok, "Escape takes back the new pin as well as its move (%r)" % (pins_text(),))
        check(len(pins()) == 1, "one pin is left after Escape (%r)" % (pins(),))

        section("Enable Pins off")
        enable_pins = param(flatten, "enablePins")
        enable_pins.setValue(False)
        ok = yield ("until", lambda: prop("natronSceneUVPinNode") == "" and idle(), POLL_TIMEOUT_S)
        check(ok, "with Enable Pins off the view edits no pins (%r)" % (prop("natronSceneUVPinNode"),))
        check(not pins(), "with Enable Pins off no pin is drawn (%r)" % (pins(),))
        click(fresh_at)
        yield settle()
        check(pins_text() == one_pin_text, "a click on a vertex with Enable Pins off adds no pin (%r)" % (pins_text(),))
        enable_pins.setValue(True)
        ok = yield ("until", lambda: prop("natronSceneUVPinNode") == flatten.getScriptName() and len(pins()) == 1 and idle(), POLL_TIMEOUT_S)
        check(ok, "turning Enable Pins back on shows the pin again (%r)" % (pins(),))

        section("3D markers")
        pick_view("Free Camera")
        ok = yield ("until", lambda: prop("natronSceneUVMode") is False and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "the view leaves UV mode")
        key(Qt.Key_F)
        yield settle()
        yield settle()
        ok = yield ("until", lambda: len(prop("natronSceneUVPinMarkers3D", [])) == 1, POLL_TIMEOUT_S)
        check(ok, "the 3D view draws one pin marker (%r)" % (prop("natronSceneUVPinMarkers3D"),))
        shot("m737-uv-pins-3d.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
