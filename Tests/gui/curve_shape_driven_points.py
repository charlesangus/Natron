"""Points of a Roto shape driven by a Curve Network's Export are locked in the viewer, at 1920x1080.

Builds CurveNetwork -> Constant -> Export targeting Roto1.<shape>.points.p1_x and p1_y, In Order,
so that the second point of a square sits at the Constant's values. With the Roto panel open, a
drag on that point is refused with a status message naming the Export and leaves the point where
the export puts it, while a drag on a point nobody drives still moves it. Turning Active off gives
the point its keyed position back.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_shape_driven_points.py <Natron binary>

Shot: curve_shape_driven_points.png (the viewer after the refused drag, the driven point boxed in
the driven colour).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 300
SETTLE_MS = 500
RENDER_MS = 1500
FPS = 24.0
FIRST, LAST = 1, 10
T = 1.0
SQUARE_X, SQUARE_Y, SQUARE_SIZE = 760.0, 340.0, 400.0
DRIVEN_INDEX = 1
FREE_INDEX = 3
DRIVEN_AT = (1000.0, 900.0)
DRAG_PX = 40
TOL = 1e-6

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _keep = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        roto = None
        shape = None
        network = None
        values = None
        export = None
        keyed = None

    S = Session()

    def point(index):
        found = S.shape.getControlPointPosition(index, T)
        return float(found[0]), float(found[1])

    def near(a, b):
        return abs(a[0] - b[0]) < TOL and abs(a[1] - b[1]) < TOL

    def visible_viewer():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if found:
            _keep["gl"] = found[0]
        return found[0] if found else None

    def to_widget(gl, p):
        origin_x, origin_y, scale_x, scale_y = [float(v) for v in gl.property("natronCanonicalToWidget")]
        return QPointF(origin_x + p[0] * scale_x, origin_y + p[1] * scale_y)

    def send_mouse(widget, kind, pos, button, buttons):
        pos = QPointF(pos)
        QApplication.sendEvent(widget, QMouseEvent(kind, pos, QPointF(widget.mapToGlobal(pos.toPoint())),
                                                   button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def drag(gl, start):
        send_mouse(gl, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 5):
            send_mouse(gl, QEvent.MouseMove, start + QPointF(DRAG_PX * i / 4.0, 0), Qt.NoButton, Qt.LeftButton)
        send_mouse(gl, QEvent.MouseButtonRelease, start + QPointF(DRAG_PX, 0), Qt.LeftButton, Qt.NoButton)

    def status_bar():
        win = sgu.main_window()
        return win.statusBar() if win is not None else None

    def driven():
        return near(point(DRIVEN_INDEX), DRIVEN_AT)

    def set_row(index, name, value):
        S.values.getParam("row%dName" % index).setValue(name)
        S.values.getParam("row%dValue" % index).setValue(value)

    def state_build():
        gt.section("build")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        # An open settings panel makes the node's viewer interact the active one.
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        S.roto = app.createNode("Roto", -1, None, props)
        require(S.roto is not None, "created a Roto", gt.plugin_problem("Roto"))
        _keep["roto"] = S.roto
        require(S.roto.getScriptName() == "Roto1", "the Roto is Roto1 (%s)" % S.roto.getScriptName())
        ctx = S.roto.getRotoContext()
        require(ctx is not None, "the Roto has curves")
        _keep["ctx"] = ctx
        S.shape = ctx.createRectangle(SQUARE_X, SQUARE_Y, SQUARE_SIZE, T)
        require(S.shape is not None, "created a square")
        _keep["shape"] = S.shape
        S.keyed = point(DRIVEN_INDEX)
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        check(viewer.connectInput(0, S.roto), "the Viewer shows the Roto")
        ok = yield from gt.wait_viewer_interface(S.roto)
        require(ok, "the Roto viewer interface is up")

        S.network = sgu.create(app, "CurveNetwork", 300, 0)
        S.values = sgu.create(app, "curve_Constant", 0, -200, S.network)
        S.export = sgu.create(app, "curve_Export", 0, -100, S.network)
        S.values.getParam("rowCount").setValue(2)
        set_row(1, "x", DRIVEN_AT[0])
        set_row(2, "y", DRIVEN_AT[1])
        check(cp.connect(S.values, S.export, "in"), "Export reads Constant")
        S.export.getParam("match").setValue(1)
        target = "Roto1.%s.points.p%d" % (S.shape.getScriptName(), DRIVEN_INDEX)
        S.export.getParam("targets").setValue("%s_x %s_y" % (target, target))
        ok = yield ("until", driven, cp.WAIT_S)
        require(ok, "the export moves point %d to %r (at %r)" % (DRIVEN_INDEX, DRIVEN_AT, point(DRIVEN_INDEX)))
        check(not gt.node_error(S.export), "Export has no error (%r)" % gt.node_error(S.export))

    def state_drag():
        gt.section("refused drag")
        ok = yield ("until", gt.viewer_up, cp.WAIT_S)
        require(ok, "the viewer is up")
        yield ("sleep", RENDER_MS)
        gl = visible_viewer()
        require(gl is not None, "the viewer is visible")
        # Escape leaves the drawing tool Roto starts in for Select All.
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
        QApplication.sendEvent(gl, QKeyEvent(QEvent.KeyRelease, Qt.Key_Escape, Qt.NoModifier))
        QApplication.processEvents()
        status = status_bar()
        require(status is not None, "the main window has a status bar")
        status.clearMessage()

        drag(gl, to_widget(gl, point(DRIVEN_INDEX)))
        yield ("sleep", SETTLE_MS)
        check(driven(), "the drag leaves the driven point where the export puts it (%r)" % (point(DRIVEN_INDEX),))
        message = str(status.currentMessage())
        check(S.export.getScriptName() in message and "drives it" in message,
              "the refused drag names the Export in the status bar (%r)" % message)
        yield ("sleep", RENDER_MS)
        gt.shot("curve_shape_driven_points.png")

        gt.section("free drag")
        free = point(FREE_INDEX)
        drag(gl, to_widget(gl, free))
        yield ("sleep", SETTLE_MS)
        moved = point(FREE_INDEX)
        report("NOTE the undriven point went from %r to %r" % (free, moved))
        check(moved[0] > free[0] + TOL, "a point nobody drives still drags")
        check(driven(), "dragging another point leaves the driven one alone")

    def state_active():
        gt.section("active")
        S.export.getParam("active").setValue(False)
        ok = yield ("until", lambda: near(point(DRIVEN_INDEX), S.keyed), cp.WAIT_S)
        check(ok, "turning Active off gives the point its keyed position back (%r, keyed %r)" % (point(DRIVEN_INDEX), S.keyed))

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("build", state_build), ("drag", state_drag), ("active", state_active)):
            yield from guarded(name, state())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
