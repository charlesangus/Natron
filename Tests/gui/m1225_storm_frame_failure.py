"""A Storm frame that fails is reported, holds its draw state, and the view draws again after it.

Graph: USDRead into Viewer1, on a point instancer the script writes: 100,000 instances of a
200-triangle grid, some 2e7 triangles. The process runs with NATRON_BUDGET_PROFILE=1, so the GPU
timer spans and Hydra's counters are read, and with NATRON_SCENE_FRAME_FAULT_HOOK=1, which lets
natronSceneFailNextFrame make the next Storm frame read as though the driver had reset the GPU:
no software rasterizer can be made to. The script checks:
  - Initial Draw Geometry draws the instances, with no error, no failed-frame hold and GPU timer
    spans and counters that are possible;
  - BBox after it draws, with no error and possible spans and counts;
  - back on Geometry, a frame made to fail shows the error in the view, puts the view's
    stormFrameFailed hold up, and warns on the USDRead;
  - BBox then draws again: the error and the node's warning are cleared, the hold is down, and
    one engine more was made (natronSceneEngineCount).

File: written under $NATRON_GUI_TEST_OUT.

Screenshots for sign-off: storm-frame-full, storm-frame-bbox, storm-frame-failed,
storm-frame-recovered.

Run through Tests/gui/run-gui-test.sh, which reads m1225_storm_frame_failure.environment.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status
0 only if every check passed.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
LOAD_TIMEOUT_S = 600.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 1000
POLL_MS = 20
INSTANCES = 100000
GRID = 10
DRAW_BBOX, DRAW_GEOMETRY = 0, 3
MAX_SPAN_MS = 1e6
MAX_COUNT = 2 ** 32

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    hooked = os.environ.get("NATRON_SCENE_FRAME_FAULT_HOOK") == "1"
    profiled = os.environ.get("NATRON_BUDGET_PROFILE") == "1"
    settings = NatronEngine.natron.getSettings()

    def write_stage(path):
        points = []
        for j in range(GRID + 1):
            for i in range(GRID + 1):
                points.append("(%g, %g, 0)" % (i * 0.08 / GRID, j * 0.08 / GRID))
        counts = []
        indices = []
        for j in range(GRID):
            for i in range(GRID):
                a = j * (GRID + 1) + i
                counts.append("4")
                indices.extend(str(n) for n in (a, a + 1, a + GRID + 2, a + GRID + 1))
        side = int(INSTANCES ** 0.5) + 1
        positions = []
        for n in range(INSTANCES):
            positions.append("(%g, %g, %g)" % ((n % side) * 0.1, (n // side) * 0.1, (n % 7) * 0.02))
        with open(path, "w") as f:
            f.write('#usda 1.0\n(\n    defaultPrim = "World"\n    metersPerUnit = 1\n    upAxis = "Y"\n)\n\n')
            f.write('def Xform "World"\n{\n')
            f.write('    def PointInstancer "Scatter"\n    {\n')
            f.write("        rel prototypes = [</World/Scatter/Protos/Grid>]\n")
            f.write("        int[] protoIndices = [%s]\n" % ", ".join(["0"] * INSTANCES))
            f.write("        point3f[] positions = [%s]\n" % ", ".join(positions))
            f.write('        def Scope "Protos"\n        {\n')
            f.write('            def Mesh "Grid"\n            {\n')
            f.write("                int[] faceVertexCounts = [%s]\n" % ", ".join(counts))
            f.write("                int[] faceVertexIndices = [%s]\n" % ", ".join(indices))
            f.write("                point3f[] points = [%s]\n" % ", ".join(points))
            f.write("                color3f[] primvars:displayColor = [(0.9, 0.4, 0.1)]\n")
            f.write("            }\n        }\n    }\n}\n")

    fixture_dir = os.path.realpath(os.path.join(OUT, "m1225_storm_frame_failure"))
    os.makedirs(fixture_dir, exist_ok=True)
    stage_path = os.path.join(fixture_dir, "scatter.usda")
    write_stage(stage_path)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(DRAW_GEOMETRY)
    usd.setPosition(0, 0)
    usd.getParam("filename").setValue(stage_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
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

    def error():
        return str(prop("natronSceneError", "") or "")

    def holds():
        return [str(h) for h in (prop("natronSceneFrameHolds") or [])]

    def engines():
        return int(prop("natronSceneEngineCount", 0))

    def presented():
        return int(prop("natronSceneDrawPresented", 0))

    def posted():
        stats = prop("natronSceneDrawStats")
        return int(dict(stats).get("posted", 0)) if stats else 0

    def scene_drawn():
        return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not error()

    def node_message():
        return str(usd.getPersistentMessage() or "")

    def grab():
        v = view()
        if v is None:
            return QImage()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height()).convertToFormat(QImage.Format_RGBX8888)

    def drawn_pixels(image):
        """Pixels unlike the corner's, which shows the background."""
        if image.isNull():
            return 0
        data = bytes(image.constBits())[:image.sizeInBytes()]
        corner = data[0:3]
        return sum(1 for i in range(0, len(data), 4) if abs(data[i] - corner[0]) + abs(data[i + 1] - corner[1]) + abs(data[i + 2] - corner[2]) > 24)

    def save(name):
        shot(name + ".png")
        image = grab()
        path = os.path.join(OUT, name + "_view.png")
        image.save(path)
        report("SHOT " + path)
        return image

    def frame_all():
        view().activateWindow()
        ok = yield ("until", lambda: view() is not None and view().isActiveWindow(), POLL_TIMEOUT_S)
        check(ok, "the scene view's window is active before the key press")
        v = view()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()
        yield ("sleep", 2 * SETTLE_MS)

    def orbit(steps_count):
        """Tumbles the view a little, for a frame that renders again."""
        navigation = settings.getParam("viewer3DNavigation")
        require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
        original = navigation.getValue()
        navigation.setValue(1)
        v = view()
        v.setFocus()
        QApplication.processEvents()
        centre = v.rect().center()

        def mouse(kind, pos, button, buttons):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.AltModifier))

        mouse(QEvent.MouseButtonPress, centre, Qt.LeftButton, Qt.LeftButton)
        for step in range(1, steps_count + 1):
            mouse(QEvent.MouseMove, centre + QPoint(step * 6, step * 2), Qt.NoButton, Qt.LeftButton)
            yield ("sleep", POLL_MS)
        mouse(QEvent.MouseButtonRelease, centre + QPoint(steps_count * 6, steps_count * 2), Qt.LeftButton, Qt.NoButton)
        navigation.setValue(original)

    def set_initial_draw(value, label):
        before = posted()
        usd.getParam("initialDraw").setValue(value)
        ok = yield ("until", lambda: posted() > before, POLL_TIMEOUT_S)
        check(ok, "%s: the draw rules changed" % label)
        target = posted()
        ok = yield ("until", lambda: presented() >= target, LOAD_TIMEOUT_S)
        check(ok, "%s: a frame with the new rules reached the screen" % label)
        yield ("sleep", SETTLE_MS)

    def check_plausible(label):
        check(not error(), "%s: no error (%r)" % (label, error()))
        check("stormFrameFailed" not in holds(), "%s: no failed-frame hold (%r)" % (label, holds()))
        if not profiled:
            report("SKIP %s: spans and counts need NATRON_BUDGET_PROFILE=1" % label)
            return
        spans = dict(dict(prop("natronSceneBudget") or {}).get("spans") or {})
        gpu = dict(spans.get("gpuHydraRender") or {})
        report("NOTE %s: gpuHydraRender last %r ms, max %r ms" % (label, gpu.get("lastMs"), gpu.get("maxMs")))
        if gpu:
            check(0 <= float(gpu.get("maxMs", 0)) <= MAX_SPAN_MS, "%s: every GPU render span is possible (max %r ms)" % (label, gpu.get("maxMs")))
        for name, span in spans.items():
            if str(name).startswith("count_"):
                value = float(dict(span).get("maxMs", 0))
                check(0 <= value < MAX_COUNT, "%s: the %s counter is possible (%r)" % (label, name, value))

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, LOAD_TIMEOUT_S)
        require(ok, "the scene view shows the instancer (%r)" % error())
        yield from frame_all()
        ok = yield ("until", lambda: presented() >= posted(), LOAD_TIMEOUT_S)
        check(ok, "the framed Geometry frame reached the screen")
        yield ("sleep", 2 * SETTLE_MS)

        section("Geometry")
        full = drawn_pixels(save("storm-frame-full"))
        report("NOTE Geometry draws %d pixels" % full)
        check(full > 0, "Geometry draws the instances")
        check_plausible("Geometry")

        section("BBox after Geometry")
        yield from set_initial_draw(DRAW_BBOX, "BBox")
        boxed = drawn_pixels(save("storm-frame-bbox"))
        report("NOTE BBox draws %d pixels" % boxed)
        check(boxed > 0, "BBox draws")
        check_plausible("BBox")

        section("a failed frame")
        if not hooked:
            report("SKIP the failed frame needs NATRON_SCENE_FRAME_FAULT_HOOK=1")
            return
        yield from set_initial_draw(DRAW_GEOMETRY, "Geometry again")
        check(not error(), "Geometry again: no error (%r)" % error())
        check(not node_message(), "Geometry again: the USDRead has no warning (%r)" % node_message())
        made = engines()
        view().setProperty("natronSceneFailNextFrame", "reset")
        yield from orbit(10)
        ok = yield ("until", lambda: bool(error()), POLL_TIMEOUT_S)
        check(ok, "the failed frame shows an error in the view")
        report("NOTE error: %r" % error())
        check("reset" in error(), "the error says the GPU context was reset (%r)" % error())
        ok = yield ("until", lambda: "stormFrameFailed" in holds(), POLL_TIMEOUT_S)
        check(ok, "the view holds the failed draw state (%r)" % holds())
        ok = yield ("until", lambda: "reset" in node_message(), POLL_TIMEOUT_S)
        check(ok, "the USDRead warns of the failed frame (%r)" % node_message())
        yield ("sleep", SETTLE_MS)
        save("storm-frame-failed")
        yield from orbit(10)
        yield ("sleep", SETTLE_MS)
        check(engines() == made, "no engine is made for the held draw state (%d, was %d)" % (engines(), made))

        section("the next draw mode")
        yield from set_initial_draw(DRAW_BBOX, "BBox after the failure")
        ok = yield ("until", lambda: not error(), POLL_TIMEOUT_S)
        check(ok, "the error clears once a frame draws (%r)" % error())
        check("stormFrameFailed" not in holds(), "the hold is down (%r)" % holds())
        ok = yield ("until", lambda: not node_message(), POLL_TIMEOUT_S)
        check(ok, "the USDRead's warning clears (%r)" % node_message())
        check(engines() == made + 1, "one engine more was made (%d, was %d)" % (engines(), made))
        recovered = drawn_pixels(save("storm-frame-recovered"))
        check(recovered > 0, "BBox draws again (%d pixels)" % recovered)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
