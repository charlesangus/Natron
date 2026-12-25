"""RotoPaint Smear: live strokes over a non-constant input paint without crashing and displace pixels.

Four strokes are dragged on the viewer with the Smear tool, the viewer rendering between pen moves:
a long fast drag, a short slow one with many small moves, one starting at the image's left edge and
one with a large brush. Afterwards the process must still be alive and the viewer must differ from the
unsmeared input along every stroke's path.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec -e NATRON_GUI_TEST_OUT=build/m201-shots/smear-stroke -e GUI_TEST_TIMEOUT=300 \\
        -w /home/bosley/git/Natron natron-dev \\
        Tests/gui/run-gui-test.sh Tests/gui/m201_smear_stroke.py build/fast/App/Natron
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 120.0
WATCHDOG_S = 300
SETTLE_MS = 300
RENDER_MS = 1500
FAST_INTERVAL_MS = 4
SLOW_INTERVAL_MS = 40
BRUSH_PX = 20.0
LARGE_BRUSH_PX = 80.0
CHANGE_THRESHOLD = 24
MIN_CHANGED_SAMPLES = 3

try:
    import NatronEngine
    from PySide6.QtCore import QPointF, Qt
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import roto_gui as rg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _keep = {}

    def lerp(a, b, n):
        return [QPointF(a.x() + (b.x() - a.x()) * i / float(n), a.y() + (b.y() - a.y()) * i / float(n)) for i in range(n + 1)]

    def dense(pts):
        out = []
        for a, b in zip(pts, pts[1:]):
            n = max(1, int(math.ceil(max(abs(b.x() - a.x()), abs(b.y() - a.y())))))
            out.extend(QPointF(a.x() + (b.x() - a.x()) * t / float(n), a.y() + (b.y() - a.y()) * t / float(n)) for t in range(n))
        out.extend(pts[-1:])
        return out

    def differs(a, b):
        return a is not None and b is not None and sum(abs(a[i] - b[i]) for i in range(3)) >= CHANGE_THRESHOLD

    def drag(gl, pts, interval_ms):
        rg.press(gl, pts[0])
        for p in pts[1:]:
            yield ("sleep", interval_ms)
            rg.move(gl, p, Qt.LeftButton)
            gl.repaint()
            QApplication.processEvents()
        rg.release(gl, pts[-1])
        yield ("sleep", SETTLE_MS)

    def steps():
        ok = yield ("until", lambda: rg.main_window() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", lambda: rg.viewer_gl() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        rg.activate()

        checker = app.createNode("CheckerBoard")
        require(checker is not None, "create CheckerBoard", gt.plugin_problem("CheckerBoard"))
        _keep["checker"] = checker
        try:
            rod = checker.getRegionOfDefinition(1, 0)
            rx1, ry1, rx2, ry2 = rod.x1, rod.y1, rod.x2, rod.y2
        except Exception:
            rx1, ry1, rx2, ry2 = 0, 0, 1920, 1080
        checker.getParam("boxSize").set((rx2 - rx1) / 40.0, (ry2 - ry1) / 40.0)

        rp, ctx = rg.open_roto(app, "RotoPaint")
        require(rp is not None, "create RotoPaint", gt.plugin_problem("RotoPaint"))
        require(ctx is not None, "the RotoPaint node has a roto context")
        _keep["rp"] = rp
        require(rp.connectInput(0, checker), "connect the RotoPaint to the CheckerBoard")
        rp.getParam("strokeHardness").setValue(1.0)
        rp.getParam("strokeOpacity").setValue(1.0)
        ok = yield from gt.wait_viewer_interface(rp)
        require(ok, "the RotoPaint viewer interface is up")
        yield ("sleep", RENDER_MS)

        gl = rg.viewer_gl()
        require(gl is not None, "the viewer is visible")
        _keep["gl"] = gl
        rg.activate()
        require(rg.untone_view(), "picked the Un-tone-mapped view")
        yield ("sleep", RENDER_MS)
        require(rg.pick_tool("EffectToolButton", "SmearTool"), "picked the smear tool")
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

        w, h = float(gl.width()), float(gl.height())
        vmap = rg.ViewerMap(gl)
        if vmap.ok:
            left = vmap.to_widget(rx1 + 3, (ry1 + ry2) / 2.0).x()
        else:
            left = w * 0.1
        baseline = rg.Grab(gl)

        plans = [
            ("fast", BRUSH_PX, FAST_INTERVAL_MS, lerp(QPointF(w * 0.3, h * 0.25), QPointF(w * 0.7, h * 0.3), 6)),
            ("slow", BRUSH_PX, SLOW_INTERVAL_MS, lerp(QPointF(w * 0.4, h * 0.42), QPointF(w * 0.5, h * 0.45), 50)),
            ("edge", BRUSH_PX, FAST_INTERVAL_MS * 3, lerp(QPointF(left, h * 0.58), QPointF(left + w * 0.25, h * 0.62), 20)),
            ("large", LARGE_BRUSH_PX, SLOW_INTERVAL_MS, lerp(QPointF(w * 0.35, h * 0.8), QPointF(w * 0.65, h * 0.78), 12)),
        ]
        for label, size, interval, pts in plans:
            gt.section("smear-%s" % label)
            rp.getParam("strokeSize").setValue(size)
            QApplication.processEvents()
            yield from drag(gl, pts, interval)
            check(rg.viewer_gl() is not None, "%s: the viewer is still up after the stroke" % label)
        yield ("sleep", RENDER_MS)

        gt.section("smear-result")
        check(rg.main_window() is not None, "the application is still alive")
        grab = rg.Grab(gl)
        for label, size, interval, pts in plans:
            changed = sum(1 for p in dense(pts) if differs(baseline.colour(p.x(), p.y()), grab.colour(p.x(), p.y())))
            check(changed >= MIN_CHANGED_SAMPLES, "%s: the viewer differs from the input along the stroke (%d samples)" % (label, changed))
        gt.shot("m201_smear_stroke.png")
        rg.clear_shapes(rp.getRotoContext())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
