"""Point markers are sized in screen pixels, whatever the extent of the geometry they mark.

Graph: GeoPrimitive (grid) -> Viewer1 with Point Markers on; then the same grid at ten times its
Grid Size; then app.createLoopPair("ParticleSolver", None, grid) on its defaults, the Viewer moved to
its ParticleSolverEnd.

Checks (natronGeoMarkerPixels is the point markers' diameter in logical pixels):
  - the grid's markers are MARKER_PIXELS wide;
  - the grid at ten times the size gives the same pixels, at the same world width;
  - the particle cloud gives the same pixels at frames 10 and 48, as it spreads;
  - a dolly in leaves the pixels unchanged while the markers' world width shrinks, and keeps the
    guide's points authored as they were.
Screenshots: m820-marker-grid.png, m820-marker-grid10.png, m820-marker-particles10.png,
m820-marker-particles48.png and m820-marker-dolly.png in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m820_point_marker_size.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 48
EARLY_FRAME = 10
SHAPE_GRID = 1
PAIR_KIND = "ParticleSolver"
MARKER_PIXELS = 4.
PIXELS_TOLERANCE = 0.5
GRID_SCALE = 10.
# Wheel steps of the dolly in; each moves the camera to 0.85 of its distance.
DOLLY_STEPS = 3

try:
    from PySide6.QtCore import QPoint, QPointF, Qt
    from PySide6.QtGui import QWheelEvent
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return hold(p)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def guide():
        """The point markers' [count, width, version], or None while they are not authored."""
        entry = prop("natronGeoGuides", {}).get("PointMarkers")
        return list(entry) if entry else None

    def pixels():
        value = prop("natronGeoMarkerPixels")
        return None if value is None else float(value)

    def pixels_near(target):
        p = pixels()
        return scene_drawn() and p is not None and abs(p - target) <= PIXELS_TOLERANCE

    def synced_at_ms():
        return prop("natronSceneSyncedAtMs", 0) or 0

    def now_ms():
        return int(time.time() * 1000)

    def settle():
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", SETTLE_MS)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    grid = make("GeoPrimitive", 300, 0)
    param(grid, "type").setValue(SHAPE_GRID)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 550)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def show(frame, label):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        check(ok, "%s: the scene view shows frame %d (%r)" % (label, frame, prop("natronSceneError")))

    def dolly_in(steps):
        v = view()
        pos = QPointF(v.width() / 2.0, v.height() / 2.0)
        for _ in range(steps):
            QApplication.sendEvent(v, QWheelEvent(pos, QPointF(v.mapToGlobal(pos.toPoint())), QPoint(0, 0),
                                                  QPoint(0, 120), Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False))
        QApplication.processEvents()

    def steps():
        section("grid")
        require(viewer.connectInput(0, grid), "connect the Viewer to the grid")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the grid (%r)" % (prop("natronSceneError"),))
        viewer.getParam("pointMarkers").setValue(True)
        ok = yield ("until", lambda: guide() is not None and pixels_near(MARKER_PIXELS), POLL_TIMEOUT_S)
        check(ok, "the grid's point markers are %g pixels wide (%r, %r)" % (MARKER_PIXELS, pixels(), guide()))
        yield from settle()
        shot("m820-marker-grid.png")
        grid_pixels = pixels() or 0.
        grid_guide = guide() or [0, 0., 0]

        section("grid x10")
        size = param(grid, "gridSize")
        before = size.get()
        size.set(before.x * GRID_SCALE, before.y * GRID_SCALE)
        ok = yield ("until", lambda: guide() is not None and guide()[2] != grid_guide[2] and pixels_near(grid_pixels),
                    POLL_TIMEOUT_S)
        check(ok, "the grid at %g times the size keeps its markers' pixels (%r, was %r)" % (GRID_SCALE, pixels(), grid_pixels))
        g = guide() or [0, 0., 0]
        check(grid_guide[1] > 0. and abs(g[1] / grid_guide[1] - 1.) < 0.05,
              "the markers' world width does not follow the grid's extent (%r, was %r)" % (g[1], grid_guide[1]))
        yield from settle()
        shot("m820-marker-grid10.png")
        size.set(before.x, before.y)

        section("particles")
        pair = app.createLoopPair(PAIR_KIND, None, grid)
        require(len(pair) == 3, "createLoopPair(%r) returns the begin, the end and the emitter (%d)" % (PAIR_KIND, len(pair)))
        begin, end, source = pair
        begin.setPosition(0, 0)
        source.setPosition(0, 150)
        end.setPosition(0, 400)
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, end), "connect the Viewer to the ParticleSolverEnd")
        cloud = {}
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame, "ParticleSolverEnd")
            if frame in (EARLY_FRAME, LAST_FRAME):
                ok = yield ("until", lambda: guide() is not None and pixels() is not None, POLL_TIMEOUT_S)
                check(ok, "frame %d: the particles' point markers are drawn (%r)" % (frame, guide()))
                yield from settle()
                cloud[frame] = pixels()
                shot("m820-marker-particles%d.png" % frame)
        report("NOTE marker pixels: grid %r, particles %r" % (grid_pixels, cloud))
        early, late = cloud.get(EARLY_FRAME), cloud.get(LAST_FRAME)
        check(early is not None and late is not None and abs(early - grid_pixels) <= PIXELS_TOLERANCE
              and abs(late - grid_pixels) <= PIXELS_TOLERANCE,
              "the particles' markers keep the grid's pixels at frames %d and %d (%r, %r, grid %r)"
              % (EARLY_FRAME, LAST_FRAME, early, late, grid_pixels))

        section("dolly")
        start = guide() or [0, 0., 0]
        start_pixels = pixels()
        dolly_in(DOLLY_STEPS)
        ok = yield ("until", lambda: guide() is not None and guide()[1] < start[1] * 0.9 and pixels_near(start_pixels or 0.),
                    POLL_TIMEOUT_S)
        g = guide() or [0, 0., 0]
        check(ok, "a dolly in keeps the markers' pixels (%r, was %r) as their world width shrinks (%r, was %r)"
              % (pixels(), start_pixels, g[1], start[1]))
        check(g[2] == start[2] and g[0] == start[0],
              "the dolly resizes the markers without authoring their points again (%r, was %r)" % (g, start))
        yield from settle()
        shot("m820-marker-dolly.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
