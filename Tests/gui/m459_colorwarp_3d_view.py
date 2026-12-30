"""ColorWarp's 3D colour-space view in the real application: the ColorWarp's Show 3D View knob draws
a 3D view of its colours, with its pins as arrows, as an inset in the viewer corner its View Corner
knob picks, over the 2D image, which keeps working outside the inset.

A CheckerBoard with four known colours (one of them above 1) feeds a Grade feeding a ColorWarp
feeding the viewer, in a 1920x1080 main window with the ColorWarp's settings panel open. Two pins
are added through Python: one maps the red box to another colour, one holds the blue box. The
script checks the viewer has no Colour Space or Output button, that the three knobs live in a
View 3D group that starts closed, turns Show 3D View on, and checks
through ViewerGL::colorSpaceViewState() and colorSpaceViewProbe() that the inset fits the viewer,
that the cloud and the pins are drawn and that each box colour has a cloud point on it. It moves the
inset to each corner, orbits and dollies inside the inset without touching the 2D pan and zoom,
checks a Ctrl-drag right and down turns and raises the eye the way the 3D viewer does, and zooms the
2D image outside it. It switches the cloud to the output with View Output and checks the
cloud follows the mix, clears when the ColorWarp cannot render, follows a Grade upstream and follows
a frame change. It clicks a pin's target to select it and checks the panel follows, drags the
selected target along one axis handle, edits a pin from Python, drags the target freely, and drags
the selected pin's falloff handle, undoing each drag; before each drag a press without motion has to
leave the pin, and each drag has to move it by the pointer's travel. Last, it checks the inset stays while the
viewer shows another node, hides with the panel and with a scene in the viewer, that the 2D Red
channel key reaches the image only away from the inset, and that turning the knob off removes it.
Saves a screenshot of every state, one per corner.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec -e NATRON_GUI_TEST_OUT=build/m459-shots -e GUI_TEST_TIMEOUT=300 \\
        -w /home/bosley/git/Natron natron-dev \\
        Tests/gui/run-gui-test.sh Tests/gui/m459_colorwarp_3d_view.py build/fast/App/Natron
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 300
SETTLE_MS = 500
RENDER_MS = 1500
DRAG_STEPS = 12
DRAG_PIXELS = 40.0
POINT_BUDGET = 20000
# Box colours in the working space; the third is above 1 so the view has to reach past the unit cube.
BOXES = [
    (0.8, 0.1, 0.1),
    (0.1, 0.6, 0.2),
    (2.5, 1.5, 0.4),
    (0.2, 0.2, 0.7),
]
MOVED_TARGET = (0.3, 0.5, 0.9)
# Where the moved pin's colour lands at a mix of 0.5: halfway from the red box to MOVED_TARGET.
HALF_MIXED = tuple(0.5 * (a + b) for a, b in zip(BOXES[0], MOVED_TARGET))
GRADE_GAIN = 2.0
FRAME_STEP = 5
# The green box's colour FRAME_STEP frames on.
LATER_GREEN = (0.9, 0.9, 0.1)
# A target well outside the cloud, to check the view's bounds grow to it.
FAR_TARGET = (4.0, 0.2, 3.0)
FREE_DRAG = (25.0, -20.0)  # screen pixels
GRAB_OFF = (4.0, 3.0)  # screen pixels from a target or handle, inside the pick radius
TUMBLE_PIXELS = 80.0
TUMBLE_DEGREES_PER_PIXEL = 0.4  # the 3D viewer's
SCREEN_TOLERANCE = 2.0
ON_POINT = 1e-3  # warp-space distance under which a colour counts as a point of the cloud

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, Q_ARG, Q_RETURN_ARG
    from PySide6.QtGui import QCursor, QKeyEvent, QMouseEvent, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QPushButton, QTreeWidget, QWidget

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Python wrappers die with their parent wrapper, so every one used later is held here.
    held = []

    def hold(obj):
        held.append(obj)
        return obj

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def visible_viewer():
        viewers = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return viewers[0] if viewers else None

    def buttons_named(name):
        win = main_window()
        return [] if win is None else win.findChildren(QPushButton, name)

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def pin_list(node):
        """The pin list, found again on every call; the panel wrapper is held so the list's
        wrapper outlives this call."""
        panel = panel_of(node)
        if panel is None:
            return None
        hold(panel)
        for tree in panel.findChildren(QTreeWidget):
            labels = [tree.headerItem().text(c) for c in range(tree.columnCount())]
            if "Target" in labels and "Source" in labels:
                return tree
        return None

    def listed_selection(node):
        tree = pin_list(node)
        if tree is None:
            return None
        return sorted(tree.indexOfTopLevelItem(item) for item in tree.selectedItems())

    def open_panel(node):
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(node_graph_view(), "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def state():
        gl = visible_viewer()
        if gl is None:
            return {}
        return QMetaObject.invokeMethod(gl, "colorSpaceViewState", Qt.DirectConnection, Q_RETURN_ARG("QVariantMap")) or {}

    def probe(rgb):
        gl = visible_viewer()
        return QMetaObject.invokeMethod(gl, "colorSpaceViewProbe", Qt.DirectConnection, Q_RETURN_ARG("QVariantMap"),
                                        Q_ARG(float, float(rgb[0])), Q_ARG(float, float(rgb[1])),
                                        Q_ARG(float, float(rgb[2]))) or {}

    def projection():
        gl = visible_viewer()
        return [float(v) for v in QMetaObject.invokeMethod(gl, "viewProjection", Qt.DirectConnection,
                                                           Q_RETURN_ARG("QVariantList"))]

    def cloud_ready():
        s = state()
        return bool(s) and not s.get("fetching", True) and s.get("pointCount", 0) > 0

    def pin_entry(index):
        """The view lists the enabled pins in the pins parameter's order; every pin here is enabled."""
        entries = state().get("pins", [])
        return entries[index] if 0 <= index < len(entries) else None

    def send_mouse(widget, kind, pos, button_, buttons, mods=Qt.NoModifier):
        pos = QPointF(pos)
        QApplication.sendEvent(widget, QMouseEvent(kind, pos, QPointF(widget.mapToGlobal(pos.toPoint())),
                                                   button_, buttons, mods))
        QApplication.processEvents()

    def drag(widget, start, end, button_=Qt.LeftButton, mods=Qt.NoModifier):
        start = QPointF(start)
        end = QPointF(end)
        send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton, mods)
        send_mouse(widget, QEvent.MouseButtonPress, start, button_, button_, mods)
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            send_mouse(widget, QEvent.MouseMove, start + (end - start) * f, Qt.NoButton, button_, mods)
        send_mouse(widget, QEvent.MouseButtonRelease, end, button_, Qt.NoButton, mods)

    def press_hold(widget, pos, mods=Qt.NoModifier):
        """A press, a move that goes nowhere and a release: a drag without motion."""
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, mods)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, mods)
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton, mods)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, mods)

    def camera_frame():
        """The eye's offset from the pivot and the up (lightness) axis, in warp space."""
        s = state()
        eye = [float(v) for v in s.get("eye", [])]
        pivot = [float(v) for v in s.get("pivot", [])]
        up = [float(v) for v in s.get("up", [])]
        if len(eye) != 3 or len(pivot) != 3 or len(up) != 3:
            return None, None
        return [eye[k] - pivot[k] for k in range(3)], up

    def dot(a, b):
        return sum(x * y for x, y in zip(a, b))

    def cross(a, b):
        return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]

    def flat(v, up):
        """v with its component along up removed."""
        d = dot(v, up)
        return [v[k] - d * up[k] for k in range(3)]

    def elevation(v, up):
        return math.degrees(math.asin(max(-1.0, min(1.0, dot(v, up) / math.sqrt(dot(v, v))))))

    def turn_about(before, after, up):
        """The right-handed turn in degrees about up that takes before to after."""
        a = flat(before, up)
        b = flat(after, up)
        return math.degrees(math.atan2(dot(cross(a, b), up), dot(a, b)))

    def click(widget, pos):
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def wheel(widget, steps, pos=None):
        pos = QPointF(widget.width() / 2.0, widget.height() / 2.0) if pos is None else QPointF(pos)
        QApplication.sendEvent(widget, QWheelEvent(pos, QPointF(widget.mapToGlobal(pos.toPoint())), QPoint(0, 0),
                                                   QPoint(0, 120 * steps), Qt.NoButton, Qt.NoModifier,
                                                   Qt.NoScrollPhase, False))
        QApplication.processEvents()

    def undo_redo(redo):
        """Ctrl+Z or Ctrl+Shift+Z with the pointer over the node graph."""
        view = node_graph_view()
        QCursor.setPos(view.mapToGlobal(view.rect().center()))
        win = main_window()
        win.activateWindow()
        QApplication.processEvents()
        QTest.keyClick(win, Qt.Key_Z, Qt.ControlModifier | (Qt.ShiftModifier if redo else Qt.NoModifier))
        QApplication.processEvents()

    def target_of(pins, index):
        t = pins.getPinTarget(index, app.timelineGetTime())
        return (t.r, t.g, t.b)

    def close(a, b, tolerance=1e-4):
        return a is not None and b is not None and all(abs(x - y) <= tolerance for x, y in zip(a, b))

    def within_bounds(p, lo, hi):
        # The view keeps its bounds in float32 while the probe answers in double, so a point
        # the bounds were grown to include can sit one float32 rounding step outside them.
        return (len(p) == 3 and len(lo) == 3 and len(hi) == 3
                and all(lo[k] - 1e-6 * abs(lo[k]) <= p[k] <= hi[k] + 1e-6 * abs(hi[k]) for k in range(3)))

    def nearest(rgb):
        return float(probe(rgb).get("nearest", -1.0))

    def on_cloud(rgb):
        d = nearest(rgb)
        return 0.0 <= d <= ON_POINT

    def wait_cloud(predicate):
        """Waits for a settled cloud for which predicate() holds."""
        return ("until", lambda: cloud_ready() and predicate(), POLL_TIMEOUT_S)

    def describe(w):
        text = ""
        if hasattr(w, "text"):
            try:
                text = w.text()
            except Exception:
                text = ""
        return "%s %r %r" % (gt.class_name(w), w.objectName(), text)

    def inset_rect():
        r = state().get("rect", [])
        return [float(v) for v in r] if len(r) == 4 else None

    def inset_centre():
        r = inset_rect()
        return QPointF(r[0] + r[2] / 2.0, r[1] + r[3] / 2.0)

    def outside_inset(gl):
        """A viewer point well away from the inset, whichever corner it is in."""
        r = inset_rect()
        x = gl.width() * (0.25 if r[0] > gl.width() / 2.0 else 0.75)
        y = gl.height() * (0.25 if r[1] > gl.height() / 2.0 else 0.75)
        return QPointF(x, y)

    MARGIN = 10.0
    CORNERS = ["topLeft", "topRight", "bottomLeft", "bottomRight"]

    def in_corner(corner):
        gl = visible_viewer()
        r = inset_rect()
        if gl is None or r is None:
            return False
        left = corner in (0, 2)
        top = corner in (0, 1)
        x_ok = abs(r[0] - MARGIN) <= 1.0 if left else abs(r[0] + r[2] - (gl.width() - MARGIN)) <= 1.0
        y_ok = abs(r[1] - MARGIN) <= 1.0 if top else abs(r[1] + r[3] - (gl.height() - MARGIN)) <= 1.0
        return x_ok and y_ok

    def check_fits():
        gl = visible_viewer()
        r = inset_rect()
        require(r is not None, "the view state reports the inset rectangle")
        report("NOTE viewer %dx%d, inset %r" % (gl.width(), gl.height(), r))
        check(r[0] >= 0 and r[1] >= 0 and r[0] + r[2] <= gl.width() and r[1] + r[3] <= gl.height(),
              "the inset lies inside the viewer (%r in %dx%d)" % (r, gl.width(), gl.height()))
        check(r[2] >= min(240.0, gl.width() - 2 * MARGIN) and r[2] <= 640.0,
              "the inset is 240 to 640 pixels wide (%r)" % (r[2],))
        check(r[3] <= 0.6 * gl.height() + 1.0, "and at most 60%% of the viewer's height (%r of %d)" % (r[3], gl.height()))

    def steps():
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        if win.isMaximized() or win.isFullScreen():
            win.showNormal()
        win.resize(1920, 1080)
        QApplication.processEvents()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        viewer.setPosition(0, 600)
        chart = app.createNode("CheckerBoard")
        require(chart is not None, "created a CheckerBoard", gt.plugin_problem("CheckerBoard"))
        chart.setPosition(0, 0)
        for i, rgb in enumerate(BOXES):
            chart.getParam("color%d" % i).set(rgb[0], rgb[1], rgb[2], 1.0)
        for name in ("lineWidth", "centerlineWidth"):
            param = chart.getParam(name)
            if param is not None:
                param.set(0.0)
        grade = app.createNode("Grade")
        require(grade is not None, "created a Grade", gt.plugin_problem("Grade"))
        grade.setPosition(0, 150)
        require(grade.connectInput(0, chart), "connected the CheckerBoard to the Grade")
        warp = app.createNode("ColorWarp")
        require(warp is not None, "created a ColorWarp", gt.plugin_problem("ColorWarp"))
        warp.setPosition(0, 300)
        require(warp.connectInput(0, grade), "connected the Grade to the ColorWarp")
        require(viewer.connectInput(0, warp), "connected the ColorWarp to the viewer")
        pins = hold(warp.getParam("pins"))
        require(pins is not None and hasattr(pins, "getPinCount"), "the ColorWarp has a pins parameter with the pin API")
        time = app.timelineGetTime()
        moved = pins.addPin(BOXES[0][0], BOXES[0][1], BOXES[0][2], 100.0, 100.0, time)
        pins.setPinTarget(moved, MOVED_TARGET[0], MOVED_TARGET[1], MOVED_TARGET[2], time)
        held_pin = pins.addPin(BOXES[3][0], BOXES[3][1], BOXES[3][2], 300.0, 100.0, time)
        check(pins.getPinCount() == 2 and (moved, held_pin) == (0, 1), "added two pins (%d)" % pins.getPinCount())

        open_panel(warp)
        ok = yield ("until", lambda: panel_of(warp) is not None, POLL_TIMEOUT_S)
        require(ok, "opened the ColorWarp's settings panel")
        ok = yield ("until", lambda: visible_viewer() is not None, POLL_TIMEOUT_S)
        require(ok, "a viewer is on screen")
        ok = yield from gt.wait_viewer_interface(warp, POLL_TIMEOUT_S)
        require(ok, "the ColorWarp's viewer interface is up")
        yield ("sleep", RENDER_MS)

        gt.section("toggle")
        check(not buttons_named("colorSpaceView") and not buttons_named("colorSpaceViewOutput"),
              "the viewer has no Colour Space or Output button")
        show = hold(warp.getParam("show3DView"))
        corner = hold(warp.getParam("viewCorner"))
        output = hold(warp.getParam("viewOutput"))
        require(show is not None and corner is not None and output is not None,
                "the ColorWarp has Show 3D View, View Corner and View Output knobs")
        group = hold(warp.getParam("view3D"))
        require(group is not None and hasattr(group, "getIsOpened"), "the ColorWarp has a View 3D group")
        check(group.getLabel() == "View 3D", "the group is labelled View 3D (%r)" % (group.getLabel(),))
        check(group.getIsOpened() is False, "the View 3D group starts closed")
        for knob in (show, corner, output):
            parent = knob.getParent()
            check(parent is not None and parent.getScriptName() == "view3D",
                  "%s lives in the View 3D group (%r)" % (knob.getScriptName(), parent.getScriptName() if parent else None))
        check(show.get() is False and output.get() is False, "Show 3D View and View Output start off")
        check(corner.get() == 3, "View Corner starts on Bottom Right (%r)" % (corner.get(),))
        gl = visible_viewer()
        wheel(gl, 2)
        yield ("sleep", SETTLE_MS)
        check(state() == {}, "no 3D view is drawn with the knob off")
        before_2d = projection()
        report("NOTE 2D projection before the inset: %r" % (before_2d,))
        gt.shot("m459-image.png")

        show.setValue(True)
        ok = yield ("until", cloud_ready, POLL_TIMEOUT_S)
        require(ok, "the cloud of the input arrives (%r)" % ({k: v for k, v in state().items() if k != "pins"},))
        s = state()
        report("NOTE state: %r" % ({k: v for k, v in s.items() if k != "pins"},))
        count = s.get("pointCount", 0)
        check(0 < count <= POINT_BUDGET * 11 // 10, "the cloud holds a bounded subsample (%d points)" % count)
        check(s.get("output") is False, "the cloud starts on the input")
        check(s.get("arrowCount") == 1 and s.get("holdCount") == 1,
              "one arrow and one hold marker are drawn (%r, %r)" % (s.get("arrowCount"), s.get("holdCount")))
        check(len(s.get("axes", [])) == 3, "the axes are named (%r)" % (s.get("axes"),))
        for rgb in BOXES:
            d = nearest(rgb)
            check(0.0 <= d <= ON_POINT, "the box colour %r is a point of the input cloud (%.2g)" % (rgb, d))
        hdr = probe(BOXES[2]).get("warp", [])
        lo = s.get("boundsMin", [])
        hi = s.get("boundsMax", [])
        check(within_bounds(hdr, lo, hi),
              "the axes reach the colour above 1 (%r in %r..%r)" % (hdr, lo, hi))
        check(close(projection(), before_2d, 1e-6), "the inset leaves the 2D pan and zoom (%r)" % (projection(),))
        gt.shot("m459-input-cloud.png")

        gt.section("inset-fit")
        check(win.width() == 1920 and win.height() == 1080, "the main window is 1920x1080 (%dx%d)" % (win.width(), win.height()))
        check(in_corner(3), "the inset sits in the bottom right corner (%r)" % (inset_rect(),))
        check_fits()

        gt.section("corners")
        for index in (0, 1, 2, 3):
            corner.set(index)
            ok = yield ("until", lambda: in_corner(index) and cloud_ready(), POLL_TIMEOUT_S)
            check(ok, "View Corner %s moves the inset there (%r)" % (CORNERS[index], inset_rect()))
            check_fits()
            yield ("sleep", SETTLE_MS)
            gt.shot("m459-corner-%s.png" % CORNERS[index])

        gt.section("orbit")
        camera = state().get("camera")
        gl = visible_viewer()
        centre = inset_centre()
        drag(gl, centre + QPointF(0, 60), centre + QPointF(80, 30), Qt.LeftButton, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        orbited = state().get("camera")
        check(orbited != camera, "a tumble drag in the inset orbits the camera (%r -> %r)" % (camera, orbited))
        check(pins.getPinCount() == 2 and close(target_of(pins, moved), MOVED_TARGET),
              "orbiting edits no pin")
        wheel(gl, 1, inset_centre())
        yield ("sleep", SETTLE_MS)
        check(state().get("camera") != orbited, "the wheel in the inset dollies the camera")
        check(close(projection(), before_2d, 1e-6), "neither moves the 2D image (%r)" % (projection(),))
        gt.shot("m459-orbited.png")

        # The 3D viewer turns its eye by a falling azimuth, a left-handed turn about up, on a drag
        # right, and raises it on a drag down, both at 0.4 degrees per pixel.
        centre = inset_centre()
        eye_before, up = camera_frame()
        require(eye_before is not None, "the view reports its eye, pivot and up axis (%r)" % ({k: v for k, v in state().items() if k != "pins"},))
        drag(gl, centre - QPointF(TUMBLE_PIXELS / 2.0, 0), centre + QPointF(TUMBLE_PIXELS / 2.0, 0), Qt.LeftButton, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        eye_after, _ = camera_frame()
        turned = turn_about(eye_before, eye_after, up)
        want = -TUMBLE_PIXELS * TUMBLE_DEGREES_PER_PIXEL
        report("NOTE tumble right: turned %.3f degrees about up, elevation %.3f -> %.3f"
               % (turned, elevation(eye_before, up), elevation(eye_after, up)))
        check(abs(turned - want) <= 0.5,
              "a Ctrl-drag right turns the eye about up as the 3D viewer does (%.2f degrees, want %.2f)" % (turned, want))
        check(abs(elevation(eye_after, up) - elevation(eye_before, up)) <= 0.05, "and leaves its elevation")
        eye_before = eye_after
        drag(gl, centre - QPointF(0, 20), centre + QPointF(0, 20), Qt.LeftButton, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        eye_after, _ = camera_frame()
        raised = elevation(eye_after, up) - elevation(eye_before, up)
        check(abs(raised - 40.0 * TUMBLE_DEGREES_PER_PIXEL) <= 0.5,
              "a Ctrl-drag down raises the eye as the 3D viewer does (%.2f degrees, want %.2f)"
              % (raised, 40.0 * TUMBLE_DEGREES_PER_PIXEL))
        check(abs(turn_about(eye_before, eye_after, up)) <= 0.05, "and leaves its turn about up")

        gt.section("2d-outside")
        dollied = state().get("camera")
        wheel(gl, 1, outside_inset(gl))
        yield ("sleep", SETTLE_MS)
        zoomed_2d = projection()
        check(not close(zoomed_2d, before_2d, 1e-6), "the wheel away from the inset zooms the 2D image (%r)" % (zoomed_2d,))
        check(state().get("camera") == dollied, "and leaves the 3D camera")
        gt.shot("m459-2d-zoomed.png")
        wheel(gl, -1, outside_inset(gl))
        yield ("sleep", SETTLE_MS)
        restored_2d = projection()

        gt.section("output")
        output.setValue(True)
        ok = yield ("until", lambda: state().get("output") is True and cloud_ready(), POLL_TIMEOUT_S)
        require(ok, "the cloud switches to the output")
        check(on_cloud(MOVED_TARGET), "the output cloud holds the moved pin's target (%.2g)" % nearest(MOVED_TARGET))
        check(not on_cloud(BOXES[0]), "and no longer the colour it moved (%.2g)" % nearest(BOXES[0]))
        check(on_cloud(BOXES[3]), "the held colour stays (%.2g)" % nearest(BOXES[3]))
        gt.shot("m459-output-cloud.png")

        gt.section("mix")
        mix = hold(warp.getParam("mix"))
        require(mix is not None, "the ColorWarp has a mix parameter")
        mix.setValue(0.5)
        ok = yield wait_cloud(lambda: on_cloud(HALF_MIXED) and not on_cloud(MOVED_TARGET))
        check(ok, "a mix of 0.5 re-fetches the output: the moved colour lands halfway (%.2g, target %.2g)"
              % (nearest(HALF_MIXED), nearest(MOVED_TARGET)))
        gt.shot("m459-output-mix.png")
        mix.setValue(1.0)
        ok = yield wait_cloud(lambda: on_cloud(MOVED_TARGET))
        check(ok, "a mix of 1 brings the moved target back (%.2g)" % nearest(MOVED_TARGET))

        gt.section("failed-fetch")
        warp.disconnectInput(0)
        ok = yield ("until", lambda: (lambda st: bool(st) and not st.get("fetching", True)
                                      and st.get("pointCount", -1) == 0)(state()), POLL_TIMEOUT_S)
        check(ok, "a ColorWarp that cannot render clears the cloud (%r)"
              % ({k: v for k, v in state().items() if k != "pins"},))
        gt.shot("m459-failed-fetch.png")
        require(warp.connectInput(0, grade), "reconnected the Grade to the ColorWarp")
        ok = yield wait_cloud(lambda: on_cloud(MOVED_TARGET))
        check(ok, "reconnecting the input brings the output cloud back")
        output.setValue(False)
        ok = yield ("until", lambda: state().get("output") is False and cloud_ready(), POLL_TIMEOUT_S)
        check(ok, "the cloud switches back to the input")
        check(state().get("pointCount") == count, "the input cloud has the same points again (%r)" % state().get("pointCount"))
        check(on_cloud(BOXES[0]), "with the moved colour back on it")

        gt.section("upstream-edit")
        gain = hold(grade.getParam("multiply"))
        require(gain is not None, "the Grade has a multiply parameter")
        graded = tuple(GRADE_GAIN * c for c in BOXES[1])
        gain.set(GRADE_GAIN, GRADE_GAIN, GRADE_GAIN, 1.0)
        ok = yield wait_cloud(lambda: on_cloud(graded) and not on_cloud(BOXES[1]))
        check(ok, "a Grade change upstream re-fetches the input (%.2g graded, %.2g plain)"
              % (nearest(graded), nearest(BOXES[1])))
        gt.shot("m459-upstream-grade.png")
        gain.set(1.0, 1.0, 1.0, 1.0)
        ok = yield wait_cloud(lambda: on_cloud(BOXES[1]) and not on_cloud(graded))
        check(ok, "undoing the Grade change re-fetches it again")

        gt.section("frame-change")
        green = hold(chart.getParam("color1"))
        for d in range(3):
            green.setValueAtTime(BOXES[1][d], time, d)
            green.setValueAtTime(LATER_GREEN[d], time + FRAME_STEP, d)
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "found the Python viewer")
        ok = yield wait_cloud(lambda: on_cloud(BOXES[1]))
        check(ok, "keying the green box leaves the current frame's cloud")
        py_viewer.seek(time + FRAME_STEP)
        ok = yield wait_cloud(lambda: on_cloud(LATER_GREEN) and not on_cloud(BOXES[1]))
        check(ok, "moving %d frames on re-fetches the cloud at the new frame (%.2g later, %.2g first)"
              % (FRAME_STEP, nearest(LATER_GREEN), nearest(BOXES[1])))
        gt.shot("m459-frame-change.png")
        py_viewer.seek(time)
        ok = yield wait_cloud(lambda: on_cloud(BOXES[1]) and not on_cloud(LATER_GREEN))
        check(ok, "moving back re-fetches the first frame's cloud")

        gt.section("select")
        entry = pin_entry(held_pin)
        require(entry is not None, "the hold pin is listed in the view's state")
        gl = visible_viewer()
        click(gl, QPointF(entry["target"][0], entry["target"][1]))
        ok = yield ("until", lambda: pins.getSelectedPin() == held_pin, POLL_TIMEOUT_S)
        check(ok, "clicking the hold pin selects it (%d)" % pins.getSelectedPin())
        ok = yield ("until", lambda: listed_selection(warp) == [held_pin], POLL_TIMEOUT_S)
        check(ok, "the panel's pin list follows (%r)" % (listed_selection(warp),))
        check(close(target_of(pins, held_pin), BOXES[3]), "a click without a move leaves the target")
        gt.shot("m459-selected-hold.png")

        entry = pin_entry(moved)
        moved_id = entry["id"] if entry else None
        require(entry is not None, "the moved pin is listed in the view's state")
        click(gl, QPointF(entry["target"][0], entry["target"][1]))
        ok = yield ("until", lambda: pins.getSelectedPin() == moved, POLL_TIMEOUT_S)
        check(ok, "clicking the moved pin's target selects it (%d)" % pins.getSelectedPin())
        ok = yield ("until", lambda: listed_selection(warp) == [moved], POLL_TIMEOUT_S)
        check(ok, "the panel's pin list follows (%r)" % (listed_selection(warp),))
        yield ("sleep", SETTLE_MS)
        check(state().get("selectedPin") == moved_id, "the view draws the selection")
        gt.shot("m459-selected.png")

        gt.section("drag-axis")
        entry = pin_entry(moved)
        require(entry is not None and "handles" in entry, "the selected target has axis handles")
        tx, ty = entry["target"]
        lengths = [math.hypot(h[0] - tx, h[1] - ty) for h in entry["handles"]]
        axis = max(range(3), key=lambda k: lengths[k])
        hx, hy = entry["handles"][axis]
        require(lengths[axis] > 30.0, "a handle is long enough on screen to grab (%r)" % (lengths,))
        grab = QPointF(tx + (hx - tx) * 0.6, ty + (hy - ty) * 0.6)
        unit = QPointF((hx - tx) / lengths[axis], (hy - ty) / lengths[axis])
        warp_before = list(entry["targetWarp"])
        knob_before = target_of(pins, moved)
        press_hold(gl, grab)
        yield ("sleep", RENDER_MS)
        check(close(target_of(pins, moved), knob_before, 1e-6),
              "pressing the axis handle without moving leaves the target (%r)" % (target_of(pins, moved),))
        drag(gl, grab, grab + unit * DRAG_PIXELS)
        yield ("sleep", RENDER_MS)
        entry = pin_entry(moved)
        warp_after = list(entry["targetWarp"]) if entry else warp_before
        knob_after = target_of(pins, moved)
        moved_on_screen = (entry["target"][0] - tx, entry["target"][1] - ty) if entry else (0.0, 0.0)
        check(math.hypot(moved_on_screen[0] - unit.x() * DRAG_PIXELS, moved_on_screen[1] - unit.y() * DRAG_PIXELS)
              <= 0.1 * DRAG_PIXELS,
              "the target moves by the drag, not to the grab point (%r on screen, dragged %r)"
              % (moved_on_screen, (unit.x() * DRAG_PIXELS, unit.y() * DRAG_PIXELS)))
        report("NOTE axis %d: warp %r -> %r, knob %r -> %r" % (axis, warp_before, warp_after, knob_before, knob_after))
        check(warp_after[axis] > warp_before[axis] + 1e-4, "the drag moves the target along the handle's axis")
        check(all(abs(warp_after[k] - warp_before[k]) < 1e-4 for k in range(3) if k != axis),
              "and only along it")
        check(not close(knob_after, knob_before), "the pins parameter holds the moved target (%r)" % (knob_after,))
        source = pins.getPinSource(moved)
        check(close((source.r, source.g, source.b), BOXES[0]), "the source stays")
        gt.shot("m459-dragged.png")

        undo_redo(False)
        ok = yield ("until", lambda: close(target_of(pins, moved), knob_before), POLL_TIMEOUT_S)
        check(ok, "one undo puts the target back (%r)" % (target_of(pins, moved),))
        undo_redo(True)
        ok = yield ("until", lambda: close(target_of(pins, moved), knob_after), POLL_TIMEOUT_S)
        check(ok, "redo moves it again (%r)" % (target_of(pins, moved),))
        undo_redo(False)
        ok = yield ("until", lambda: close(target_of(pins, moved), knob_before), POLL_TIMEOUT_S)
        check(ok, "and undo takes it back for the rest of the check")

        gt.section("pin-from-python")
        pins.setPinTarget(moved, FAR_TARGET[0], FAR_TARGET[1], FAR_TARGET[2], app.timelineGetTime())
        far_warp = probe(FAR_TARGET).get("warp", [])
        require(len(far_warp) == 3, "the probe maps the far target to the warp space")
        ok = yield ("until", lambda: pin_entry(moved) is not None
                    and close(list(pin_entry(moved)["targetWarp"]), far_warp, 1e-4), POLL_TIMEOUT_S)
        entry = pin_entry(moved)
        check(ok, "a target set from Python moves the drawn target (%r, want %r)"
              % (entry["targetWarp"] if entry else None, far_warp))
        s = state()
        lo = s.get("boundsMin", [])
        hi = s.get("boundsMax", [])
        check(within_bounds(far_warp, lo, hi),
              "the view's bounds grow to the new target (%r in %r..%r)" % (far_warp, lo, hi))
        gt.shot("m459-pin-from-python.png")
        pins.setPinTarget(moved, knob_before[0], knob_before[1], knob_before[2], app.timelineGetTime())
        ok = yield ("until", lambda: pin_entry(moved) is not None
                    and close(list(pin_entry(moved)["targetWarp"]), warp_before, 1e-4), POLL_TIMEOUT_S)
        check(ok, "setting it back from Python moves the drawn target back")

        gt.section("drag-free")
        entry = pin_entry(moved)
        require(entry is not None, "the moved pin is still listed")
        start = QPointF(entry["target"][0], entry["target"][1])
        offset = QPointF(FREE_DRAG[0], FREE_DRAG[1])
        grab = start + QPointF(*GRAB_OFF)
        knob_free_before = target_of(pins, moved)
        press_hold(gl, grab)
        yield ("sleep", RENDER_MS)
        check(close(target_of(pins, moved), knob_free_before, 1e-6),
              "pressing beside the target without moving leaves it (%r)" % (target_of(pins, moved),))
        drag(gl, grab, grab + offset)
        yield ("sleep", RENDER_MS)
        entry = pin_entry(moved)
        moved_to = QPointF(entry["target"][0], entry["target"][1]) if entry else start
        aim = start + offset
        report("NOTE free drag: target on screen %r -> %r, aim %r" % (start, moved_to, aim))
        check(math.hypot(moved_to.x() - aim.x(), moved_to.y() - aim.y()) <= SCREEN_TOLERANCE,
              "dragging the target from beside it moves it by the drag (%r, aim %r)" % (moved_to, aim))
        knob_free_after = target_of(pins, moved)
        check(not close(knob_free_after, knob_free_before), "the pins parameter holds the dragged target (%r)" % (knob_free_after,))
        source = pins.getPinSource(moved)
        check(close((source.r, source.g, source.b), BOXES[0]), "the source stays")
        gt.shot("m459-dragged-free.png")
        undo_redo(False)
        ok = yield ("until", lambda: close(target_of(pins, moved), knob_free_before), POLL_TIMEOUT_S)
        check(ok, "one undo puts the freely dragged target back (%r)" % (target_of(pins, moved),))

        gt.section("falloff-handle")
        entry = pin_entry(moved)
        require(entry is not None and "falloffHandle" in entry, "the selected pin has a falloff handle")
        sx, sy = entry["source"]
        fx, fy = entry["falloffHandle"]
        length = math.hypot(fx - sx, fy - sy)
        report("NOTE falloff handle %r from source %r (%.1f px), falloff %r" % ((fx, fy), (sx, sy), length, entry.get("falloff")))
        require(length > 10.0, "the falloff handle is clear of the source on screen (%.1f px)" % length)
        unit = QPointF((fx - sx) / length, (fy - sy) / length)
        falloff_before = pins.getPinFalloff(moved, app.timelineGetTime())
        target_before = target_of(pins, moved)
        handle = QPointF(fx, fy)
        press_hold(gl, handle + QPointF(*GRAB_OFF))
        yield ("sleep", RENDER_MS)
        check(abs(pins.getPinFalloff(moved, app.timelineGetTime()) - falloff_before) < 1e-9,
              "pressing beside the falloff handle without moving leaves the falloff (%r)"
              % (pins.getPinFalloff(moved, app.timelineGetTime()),))
        drag(gl, handle, handle + unit * DRAG_PIXELS)
        yield ("sleep", RENDER_MS)
        falloff_after = pins.getPinFalloff(moved, app.timelineGetTime())
        report("NOTE falloff %r -> %r" % (falloff_before, falloff_after))
        check(falloff_after > falloff_before + 1e-4, "dragging the handle outward widens the falloff (%r -> %r)"
              % (falloff_before, falloff_after))
        check(close(target_of(pins, moved), target_before), "and leaves the target")
        entry = pin_entry(moved)
        check(entry is not None and abs(entry.get("falloff", 0.0) - falloff_after) < 1e-4,
              "the view draws the new falloff (%r)" % (entry.get("falloff") if entry else None,))
        if entry is not None and "falloffHandle" in entry:
            moved_handle = QPointF(entry["falloffHandle"][0], entry["falloffHandle"][1])
            aim = handle + unit * DRAG_PIXELS
            check(math.hypot(moved_handle.x() - aim.x(), moved_handle.y() - aim.y()) <= SCREEN_TOLERANCE,
                  "the handle follows the pointer (%r, aim %r)" % (moved_handle, aim))
        gt.shot("m459-falloff-handle.png")
        undo_redo(False)
        ok = yield ("until", lambda: abs(pins.getPinFalloff(moved, app.timelineGetTime()) - falloff_before) < 1e-9, POLL_TIMEOUT_S)
        check(ok, "one undo puts the falloff back (%r)" % (pins.getPinFalloff(moved, app.timelineGetTime()),))
        undo_redo(True)
        ok = yield ("until", lambda: abs(pins.getPinFalloff(moved, app.timelineGetTime()) - falloff_after) < 1e-9, POLL_TIMEOUT_S)
        check(ok, "redo widens it again")
        undo_redo(False)
        ok = yield ("until", lambda: abs(pins.getPinFalloff(moved, app.timelineGetTime()) - falloff_before) < 1e-9, POLL_TIMEOUT_S)
        check(ok, "and undo takes it back for the rest of the check")

        gt.section("other-node-viewed")
        app.clearSelection()
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, chart), "the viewer views the CheckerBoard")
        ok = yield ("until", cloud_ready, POLL_TIMEOUT_S)
        check(ok, "the inset stays while the ColorWarp's panel is open")
        check(state().get("node") == warp.getScriptName(), "for that ColorWarp (%r)" % (state().get("node"),))
        check(on_cloud(BOXES[0]), "its input cloud holds the red box (%.2g)" % nearest(BOXES[0]))
        gt.shot("m459-other-node-viewed.png")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, warp), "the viewer views the ColorWarp again")

        gt.section("panel-closed")
        gt.close_all_panels()
        ok = yield ("until", lambda: state() == {}, POLL_TIMEOUT_S)
        check(ok, "closing the ColorWarp's panel hides the inset")
        check(show.get() is True, "and leaves Show 3D View on")
        gt.shot("m459-panel-closed.png")
        open_panel(warp)
        ok = yield ("until", cloud_ready, POLL_TIMEOUT_S)
        check(ok, "reopening the panel brings the inset back")

        gt.section("2d-keys")
        channels = viewer.getParam("displayChannels")
        require(channels is not None, "the viewer has a displayChannels parameter")
        channels_before = channels.get()
        gl = visible_viewer()

        def red_key():
            for kind in (QEvent.KeyPress, QEvent.KeyRelease):
                QApplication.sendEvent(gl, QKeyEvent(kind, Qt.Key_R, Qt.NoModifier, "r"))
            QApplication.processEvents()

        QCursor.setPos(gl.mapToGlobal(inset_centre().toPoint()))
        yield ("sleep", SETTLE_MS)
        red_key()
        yield ("sleep", SETTLE_MS)
        check(channels.get() == channels_before,
              "the 2D Red channel key does nothing over the inset (%r -> %r)" % (channels_before, channels.get()))
        QCursor.setPos(gl.mapToGlobal(outside_inset(gl).toPoint()))
        yield ("sleep", SETTLE_MS)
        red_key()
        yield ("sleep", SETTLE_MS)
        check(channels.get() != channels_before,
              "away from the inset it reaches the image (%r -> %r)" % (channels_before, channels.get()))
        red_key()
        yield ("sleep", SETTLE_MS)
        check(channels.get() == channels_before, "and pressing it again restores the channels (%r)" % (channels.get(),))
        check(cloud_ready(), "the inset stays on")

        gt.section("scene-hides")
        camera = app.createNode("USDCamera")
        require(camera is not None, "created a USDCamera", gt.plugin_problem("USDCamera"))
        camera.setPosition(300, 300)
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, camera), "the viewer views the USDCamera")
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("SceneViewport")), POLL_TIMEOUT_S)
        require(ok, "the viewer shows the scene")
        yield ("sleep", RENDER_MS)
        check(state() == {}, "no inset is drawn while a scene is shown")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, warp), "the viewer views the ColorWarp again")
        ok = yield ("until", lambda: visible_viewer() is not None and cloud_ready(), POLL_TIMEOUT_S)
        check(ok, "the inset comes back with the image")

        gt.section("off")
        show.setValue(False)
        ok = yield ("until", lambda: state() == {}, POLL_TIMEOUT_S)
        check(ok, "turning Show 3D View off removes the inset")
        check(close(projection(), restored_2d, 1e-6), "and leaves the 2D pan and zoom (%r -> %r)" % (restored_2d, projection()))
        gt.shot("m459-off.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
