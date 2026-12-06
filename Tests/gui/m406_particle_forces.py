"""A particle fountain pushed by the force nodes: ParticleForce, ParticleWind, ParticleCurlNoise and ParticleInteract in a
particle solver block, with a ParticleWrangle setting the particles' size.

Graph: an empty point stream -> ParticleLoopBegin (Prev Frame) -> ParticleEmit (Source: a raised grid)
-> ParticleWrangle (f@pscale = 0.04;) -> ParticleForce (gravity) -> ParticleWind -> ParticleCurlNoise -> ParticleInteract
-> ParticleLoopEnd -> GeoToUSD -> Viewer1. The block's two ends are made by
app.createLoopPair("ParticleLoop"). The stage is read by flattening the GeoToUSD to a .usda
through a probe USDWrite and opening it with pxr.

Checks:
  - pair: createLoopPair("ParticleLoop") returns a ParticleLoopBegin and a ParticleLoopEnd;
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the scene view with
    no error;
  - frame 48: the Points prim holds particles, with widths authored by the ParticleWrangle's pscale;
  - ParticleWind, ParticleCurlNoise and ParticleInteract: switching a node's Enable knob off changes the particles'
    positions at frame 48 (a digest of the positions differs), and back on restores them;
  - ParticleForce: switched off, the particles do not fall (their mean height is higher).
Screenshot: m406-particle-forces-frame48-view.png in $NATRON_GUI_TEST_OUT, the scene view framed on the
particles and enlarged.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m406_particle_forces.py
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
BIRTH_RATE = 2000.0
LIFE = 1.2
LIFE_VARIANCE = 0.2
INITIAL_VELOCITY = (0.0, 6.0, 0.0)
VELOCITY_VARIANCE = (1.5, 1.5, 1.5)
GRID_HEIGHT = 0.5
PSCALE = "f@pscale = 0.04;"
INTERACT_RADIUS = 0.3
MIN_DIGEST_CHANGE = 1e-4
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
# GeoPrimitive's Type, GeoWrangle's Run Over, ParticleLoopBegin's Method.
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
METHOD_PREV_FRAME = 0
PAIR_KIND = "ParticleLoop"
BEGIN_ID = "ParticleLoopBegin"
END_ID = "ParticleLoopEnd"

try:
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QSplitter
    from pxr import Usd, UsdGeom

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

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

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

    def now_ms():
        return int(time.time() * 1000)

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    # The emitter: a grid raised a little.
    grid = make("GeoPrimitive", 400, 0)
    param(grid, "type").setValue(SHAPE_GRID)
    raise_grid = make("GeoTransform", 400, 100)
    require(raise_grid.connectInput(0, grid), "connect the grid into the GeoTransform that raises it")
    param(raise_grid, "translate").set(0.0, GRID_HEIGHT, 0.0)

    # The solver block: an empty stream in, createLoopPair's begin and end, the body between them.
    empty = make("GeoPrimitive", 0, 0)
    param(empty, "type").setValue(SHAPE_CUBE)
    clear = make("GeoWrangle", 0, 100)
    require(clear.connectInput(0, empty), "connect the cube into the wrangle that removes its points")
    param(clear, "runOver").setValue(RUN_OVER_POINTS)
    param(clear, "snippet").setValue(EMPTY_STREAM)

    pair = app.createLoopPair(PAIR_KIND)
    require(len(pair) == 2, "createLoopPair(%r) returns two nodes (%d)" % (PAIR_KIND, len(pair)))
    begin, end = pair
    begin.setPosition(0, 200)
    end.setPosition(0, 750)
    require(begin.connectInput(0, clear), "connect the empty stream into the ParticleLoopBegin")
    param(begin, "method").setValue(METHOD_PREV_FRAME)

    source = make("ParticleEmit", 0, 300)
    require(source.connectInput(0, begin), "connect the ParticleLoopBegin into the ParticleEmit's Particles input")
    require(source.connectInput(1, raise_grid), "connect the raised grid into the ParticleEmit's Source input")
    param(source, "birthRate").setValue(BIRTH_RATE)
    param(source, "life").setValue(LIFE)
    param(source, "lifeVariance").setValue(LIFE_VARIANCE)
    param(source, "initialVelocity").set(*INITIAL_VELOCITY)
    param(source, "velocityVariance").set(*VELOCITY_VARIANCE)

    size = make("ParticleWrangle", 0, 400)
    require(size.connectInput(0, source), "connect the ParticleEmit into the ParticleWrangle")
    param(size, "snippet").setValue(PSCALE)
    force = make("ParticleForce", 0, 450)
    require(force.connectInput(0, size), "connect the ParticleWrangle into the ParticleForce")
    wind = make("ParticleWind", 0, 500)
    require(wind.connectInput(0, force), "connect the ParticleForce into the ParticleWind")
    curl = make("ParticleCurlNoise", 0, 550)
    require(curl.connectInput(0, wind), "connect the ParticleWind into the ParticleCurlNoise")
    interact = make("ParticleInteract", 0, 600)
    require(interact.connectInput(0, curl), "connect the ParticleCurlNoise into the ParticleInteract")
    param(interact, "radius").setValue(INTERACT_RADIUS)
    param(interact, "usePscale").setValue(False)
    end.disconnectInput(0)
    require(end.connectInput(0, interact), "connect the ParticleInteract into the ParticleLoopEnd")

    to_usd = make("GeoToUSD", 0, 850)
    require(to_usd.connectInput(0, end), "connect the ParticleLoopEnd into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 950)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    probe = make("USDWrite", 300, 850)
    counter = [0]

    def read_stage(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "forces%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def points_prim(stage):
        for prim in stage.Traverse():
            if prim.IsA(UsdGeom.Points):
                return UsdGeom.Points(prim)
        return None

    def show(frame):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def frame_all():
        """Frames the scene view on what it shows (A), waits for it to draw, then frames again.

        The framing is computed off the main thread from the stage as it stands when the request is
        served, so the key is sent to the SceneViewport itself, and sent a second time once the view
        has settled on the frame, so a request served against a still-syncing stage is replaced.
        """
        for _ in range(2):
            v = view()
            win = v.window()
            win.activateWindow()
            v.setFocus()
            QApplication.processEvents()
            QTest.keyClick(v, Qt.Key_A)
            QApplication.processEvents()
            v.update()
            yield ("sleep", SETTLE_MS)
            yield ("until", scene_drawn, POLL_TIMEOUT_S)
        report("NOTE free camera (pivot xyz, distance, azimuth, elevation, fovY): %r"
               % (view().property("natronSceneFreeCamera"),))

    def enlarge_view_pane():
        """Gives the scene view's pane nearly all of the window; returns the splitter sizes to restore."""
        win = view().window()
        win.resize(1920, 1080)
        QApplication.processEvents()
        saved = []
        child = view()
        while child is not None and child is not win:
            parent = child.parentWidget()
            if isinstance(parent, QSplitter):
                index = parent.indexOf(child)
                saved.append((parent, parent.sizes()))
                parent.setSizes([4000 if i == index else 1 for i in range(parent.count())])
            child = parent
        QApplication.processEvents()
        return saved

    def restore_panes(saved):
        for splitter, sizes in saved:
            splitter.setSizes(sizes)
        QApplication.processEvents()

    def show_graph():
        """Centres the node graph on the solver block."""
        g = node_graph_view()
        if g is not None:
            g.centerOn(200, 500)

    def read_points(frame):
        """The stage, its Points prim and the point positions at frame. The stage is returned so it stays open."""
        stage = read_stage(frame)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % frame)
        points = points_prim(stage)
        require(points is not None, "the stage at frame %d has a Points prim" % frame)
        positions = [tuple(p) for p in (points.GetPointsAttr().Get() or [])]
        check(len(positions) > 0, "frame %d: the Points prim holds particles (%d)" % (frame, len(positions)))
        return stage, points, positions

    def digest(positions):
        """The count and the sums of the coordinates; two different particle sets differ here."""
        return (len(positions),) + tuple(sum(p[c] for p in positions) for c in range(3))

    def mean_y(positions):
        return sum(p[1] for p in positions) / len(positions) if positions else 0.0

    def differs(a, b):
        return a[0] != b[0] or any(abs(x - y) > MIN_DIGEST_CHANGE for x, y in zip(a[1:], b[1:]))

    def steps():
        section("pair")
        check(begin.getPluginID() == BEGIN_ID and end.getPluginID() == END_ID,
              "createLoopPair(%r) gives [%s, %s] (got %s, %s)" % (PAIR_KIND, BEGIN_ID, END_ID,
                                                              begin.getPluginID(), end.getPluginID()))

        section("playback")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
        show_graph()
        yield from frame_all()
        saved = enlarge_view_pane()
        yield ("sleep", SETTLE_MS)
        yield from frame_all()
        shot("m406-particle-forces-frame48-view.png")
        restore_panes(saved)

        section("frame 48")
        stage, points, base_positions = read_points(LAST_FRAME)
        base = digest(base_positions)
        base_y = mean_y(base_positions)
        report("NOTE frame %d: %d points, mean height %.4f" % (LAST_FRAME, base[0], base_y))
        widths = list(points.GetWidthsAttr().Get() or [])
        check(bool(points.GetWidthsAttr().HasAuthoredValue()) and len(widths) > 0 and all(w > 0.0 for w in widths),
              "frame 48: the particles have positive widths from the ParticleWrangle's pscale (%s)" % (widths[:3],))

        section("enable knobs")
        for label, node in (("ParticleWind", wind), ("ParticleCurlNoise", curl), ("ParticleInteract", interact)):
            param(node, "enable").setValue(False)
            stage_off, points_off, off_positions = read_points(LAST_FRAME)
            check(differs(base, digest(off_positions)),
                  "%s off changes the particle positions at frame 48 (%s -> %s)" % (label, base, digest(off_positions)))
            param(node, "enable").setValue(True)
            stage_on, points_on, on_positions = read_points(LAST_FRAME)
            check(not differs(base, digest(on_positions)), "%s back on restores the positions" % label)

        section("gravity")
        param(force, "enable").setValue(False)
        stage_off, points_off, off_positions = read_points(LAST_FRAME)
        off_y = mean_y(off_positions)
        report("NOTE ParticleForce off: mean height %.4f against %.4f with it on" % (off_y, base_y))
        check(off_y > base_y, "ParticleForce off: the particles do not fall (mean height %.4f > %.4f)" % (off_y, base_y))
        param(force, "enable").setValue(True)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
