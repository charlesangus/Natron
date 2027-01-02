"""The Roto overlay drawn through a downstream 2x Transform is tessellated for the size it shows at.

A grey Constant feeds a Roto holding one ellipse (four curved segments), then a Transform, and the
viewer shows the Transform with only the Roto's panel open, so the Transform's own handle is not
drawn. Nothing is selected, so only the curve and its feather are drawn. The viewer is fitted, then
zoomed to 50%. Cases, in order:
  transform-scale1   Transform scale 1
  transform-scale2   Transform scale 2 about the ellipse's centre
  plain-zoom100      the viewer shows the Roto itself at 100%, the same screen size as scale 2
The vertex count of each case is the overlay draw probe's per-pass "vertices" (NATRON_OVERLAY_DRAW_LOG,
set with NATRON_OVERLAY_PROBE_GL=nodash in the .environment file beside this script) of the passes
that drew the Roto's overlay. Scale 2 must draw about twice the vertices of scale 1 (within 25%),
and the plain Roto at the same effective zoom about as many as scale 2 (within 5%). The ellipse is
sized so its segments stay clear of the points-per-segment floor and cap in every case.

Screenshots: m829-transform-scale1.png, m829-transform-scale2.png and m829-plain-zoom100.png, grabs of
the viewer alone.

Run in the natron-dev container:
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m829/out GUI_TEST_TIMEOUT=360 \\
        Tests/gui/run-gui-test.sh Tests/gui/m829_overlay_density_under_zoom.py <AppImage or build/fast/App/Natron>'
"""
import json
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 300
SETTLE_MS = 500
RENDER_MS = 1500
TIME = 1.0
ELLIPSE_DIAMETER = 300.0
BASE_ZOOM_PERCENT = 50
PLAIN_ZOOM_PERCENT = 100
SCALE_UP = 2.0
RATIO_TOL = 0.25
SAME_TOL = 0.05
MEASURE_PASSES = 3

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = []
    state = {}
    DRAW_LOG = os.environ.get("NATRON_OVERLAY_DRAW_LOG", "").strip()

    def hold(obj):
        held.append(obj)
        return obj

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def visible_viewer():
        for w in gt.widgets_of("ViewerGL"):
            try:
                if w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def roto_panel_open():
        for w in gt.widgets_of("RotoPanel"):
            try:
                if w.isVisible():
                    return True
            except RuntimeError:
                continue
        return False

    def mapping():
        value = state["gl"].property("natronCanonicalToWidget")
        if not value or len(value) != 4:
            return None
        m = tuple(float(v) for v in value)
        return m if m[2] != 0. and m[3] != 0. else None

    def to_canonical(wx, wy):
        ox, oy, sx, sy = mapping()
        return (wx - ox) / sx, (wy - oy) / sy

    def stale_cue_visible():
        return bool(state["gl"].property("natronStaleCueVisible"))

    def redraw():
        state["gl"].repaint()
        QApplication.processEvents()

    def park_cursor():
        gl = state["gl"]
        pos = QPointF(4.0, gl.height() - 4.0)
        QApplication.sendEvent(gl, QMouseEvent(QEvent.MouseMove, pos, QPointF(gl.mapToGlobal(pos.toPoint())),
                                               Qt.NoButton, Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible():
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    break
            except RuntimeError:
                continue
        QApplication.processEvents()

    def set_zoom(percent):
        QMetaObject.invokeMethod(state["gl"], "zoomSlot", Q_ARG(int, percent))
        QApplication.processEvents()

    def grab_viewer():
        w = state["gl"]
        QApplication.processEvents()
        origin = w.mapToGlobal(QPoint(0, 0))
        # A widget grab of the GL viewer can come out blank under llvmpipe; the screen is grabbed.
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), w.width(), w.height()).toImage()

    def log_size():
        try:
            return os.path.getsize(DRAW_LOG)
        except OSError:
            return 0

    def passes_since(offset):
        """The probe's pass records written after offset that drew the Roto's overlay."""
        roto_name = state["roto_name"]
        out = []
        try:
            with open(DRAW_LOG, "rb") as f:
                f.seek(offset)
                data = f.read()
        except OSError:
            return out
        for line in data.decode("utf-8", "replace").splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except ValueError:
                continue
            if "vertices" not in record:
                continue
            for overlay in record.get("overlays", []):
                if overlay.get("node") == roto_name and overlay.get("visible"):
                    out.append(record)
                    break
        return out

    def measure(label):
        """Generator: the Roto's steady per-pass vertex count for the current view, and a viewer grab."""
        park_cursor()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: not stale_cue_visible(), POLL_TIMEOUT_S)
        gt.require(ok, "%s: the stale-work cue is gone" % label)
        redraw()
        offset = log_size()
        for _ in range(MEASURE_PASSES):
            redraw()
        ok = yield ("until", lambda: len(passes_since(offset)) >= MEASURE_PASSES, POLL_TIMEOUT_S)
        passes = passes_since(offset)
        gt.require(ok, "%s: the draw probe logged %d passes drawing the Roto's overlay (%d found)"
                   % (label, MEASURE_PASSES, len(passes)))
        counts = [int(p["vertices"]) for p in passes]
        check(len(set(counts)) == 1, "%s: every steady pass draws the same vertex count %r" % (label, counts))
        image = grab_viewer()
        path = os.path.join(gt.OUT, "m829-%s.png" % label)
        if image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)
        report("NOTE %s: %d overlay vertices per pass" % (label, counts[-1]))
        state[label] = counts[-1]

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        win = main_window()
        win.activateWindow()
        win.raise_()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("setup")
        gt.require(DRAW_LOG != "", "NATRON_OVERLAY_DRAW_LOG is set, from m829_overlay_density_under_zoom.environment")
        report("NOTE draw probe log %s, NATRON_OVERLAY_PROBE_GL=%r"
               % (DRAW_LOG, os.environ.get("NATRON_OVERLAY_PROBE_GL")))
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        bg = app.createNode("Constant")
        gt.require(bg is not None, "create a Constant", gt.plugin_problem("Constant"))
        bg.getParam("color").set(0.5, 0.5, 0.5, 1.0)
        closed_panel = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        roto = app.createNode("Roto", -1, None, closed_panel)
        gt.require(roto is not None, "create a Roto", gt.plugin_problem("Roto"))
        transform = app.createNode("Transform", -1, None, closed_panel)
        gt.require(transform is not None, "create a Transform", gt.plugin_problem("Transform"))
        bg.setPosition(0, 0)
        roto.setPosition(0, 150)
        transform.setPosition(0, 300)
        viewer.setPosition(0, 450)
        gt.require(roto.connectInput(0, bg), "the Constant feeds the Roto")
        gt.require(transform.connectInput(0, roto), "the Roto feeds the Transform")
        gt.require(viewer.connectInput(0, transform), "the Transform feeds the viewer")
        state["roto_name"] = roto.getScriptName()
        context = hold(roto.getRotoContext())
        gt.require(context is not None, "the Roto has a roto context")

        ok = yield ("until", lambda: visible_viewer() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        state["gl"] = visible_viewer()
        ok = yield ("until", lambda: mapping() is not None, POLL_TIMEOUT_S)
        gt.require(ok, "the viewer publishes natronCanonicalToWidget")
        yield ("sleep", RENDER_MS)
        fit_viewer()
        yield ("sleep", SETTLE_MS)
        gl = state["gl"]
        cx, cy = to_canonical(gl.width() * 0.5, gl.height() * 0.5)
        cx, cy = float(round(cx)), float(round(cy))
        ellipse = hold(context.createEllipse(cx, cy, ELLIPSE_DIAMETER, True, TIME))
        gt.require(ellipse is not None, "created the ellipse at (%g, %g)" % (cx, cy))
        transform.getParam("center").set(cx, cy)

        graphs = gt.widgets_of("NodeGraph")
        gt.require(len(graphs) > 0, "the node graph exists")
        app.selectNode(roto, True)
        # The slot does not need the graph on screen, so any NodeGraph will do.
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", roto_panel_open, POLL_TIMEOUT_S)
        gt.require(ok, "the Roto's settings panel is open")
        ok = yield from gt.wait_viewer_interface(roto, POLL_TIMEOUT_S)
        gt.require(ok, "the Roto's viewer interface is up")
        fit_viewer()
        yield ("sleep", SETTLE_MS)
        set_zoom(BASE_ZOOM_PERCENT)
        yield ("sleep", RENDER_MS)
        base = mapping()
        report("NOTE viewer %dx%d, mapping at %d%% %r" % (gl.width(), gl.height(), BASE_ZOOM_PERCENT, base))

        gt.section("transform-scale1")
        transform.getParam("scale").set(1.0, 1.0)
        yield ("sleep", RENDER_MS)
        yield from measure("transform-scale1")

        gt.section("transform-scale2")
        transform.getParam("scale").set(SCALE_UP, SCALE_UP)
        yield ("sleep", RENDER_MS)
        check(mapping() == base, "the viewer's own zoom is unchanged by the Transform")
        yield from measure("transform-scale2")

        gt.section("plain-zoom100")
        # connectInput refuses an occupied input, so the Transform has to come out first.
        viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, roto), "the Roto feeds the viewer directly")
        yield ("sleep", RENDER_MS)
        fit_viewer()
        yield ("sleep", SETTLE_MS)
        set_zoom(PLAIN_ZOOM_PERCENT)
        yield ("sleep", RENDER_MS)
        yield from measure("plain-zoom100")

        gt.section("density")
        one, two, plain = state["transform-scale1"], state["transform-scale2"], state["plain-zoom100"]
        gt.require(one > 0, "the Roto's overlay draws vertices at Transform scale 1 (%d)" % one)
        ratio = float(two) / float(one)
        check(abs(ratio - SCALE_UP) <= RATIO_TOL * SCALE_UP,
              "a 2x downstream scale draws about twice the overlay vertices: %d then %d, ratio %.3f (want %.2f within %d%%)"
              % (one, two, ratio, SCALE_UP, int(RATIO_TOL * 100)))
        check(two > 0 and abs(plain - two) <= SAME_TOL * two,
              "the plain Roto at %d%% draws as many vertices as under the 2x Transform at %d%%: %d and %d (within %d%%)"
              % (PLAIN_ZOOM_PERCENT, BASE_ZOOM_PERCENT, plain, two, int(SAME_TOL * 100)))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
