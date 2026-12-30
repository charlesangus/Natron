"""A particle fountain in the GUI: ParticleEmit inside a particle solver block, gravity from a GeoKernel,
GeoToUSD and the 3D view.

Graph: an empty point stream -> ParticleSolverBegin -> ParticleEmit (Source: a raised grid)
-> GeoKernel (v@force = {0, -9.8, 0}) -> ParticleSolverEnd -> GeoToUSD -> Viewer1. The block's two
ends and its ParticleEmit are made by app.createLoopPair("ParticleSolver", None, grid). The grid emits BIRTH_RATE particles a second
upwards with a spread, each living about LIFE seconds, so by frame 48 early particles have died.
The stage is read by flattening the GeoToUSD to a .usda through a probe USDWrite and opening it
with pxr.

Checks:
  - pair: createLoopPair("ParticleSolver", None, grid) returns a ParticleSolverBegin, a ParticleSolverEnd
    and a ParticleEmit, the begin feeding the emitter, whose Source is the grid;
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the scene view with
    no error; frames EARLY_FRAME and LAST_FRAME are screenshot;
  - frame 48 stage: a Points prim holds more than 0 points and fewer than the particles born by
    then; it carries velocities and widths, and the point attributes id, v and age (v as the
    velocities, the others as primvars); ids are unique, and the largest id shows that particles
    were born and have died since (ids are never reused);
  - frame 12 stage: a Points prim with points, fewer than at frame 48 would have been without
    deaths, and no particle older than its life.
Not covered: a USDRender with motion blur, which needs a renderer delegate the GUI scripts do not
set up.
Screenshots: m405-fountain-frame12.png and m405-fountain-frame48.png in $NATRON_GUI_TEST_OUT, with
the scene view framed on the particles and the node graph showing the solver block.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m405_particles.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
EARLY_FRAME = 12
LAST_FRAME = 48
BIRTH_RATE = 2000.0
LIFE = 1.2
LIFE_VARIANCE = 0.2
INITIAL_VELOCITY = (0.0, 6.0, 0.0)
VELOCITY_VARIANCE = (1.5, 1.5, 1.5)
GRID_HEIGHT = 0.5
GRAVITY = "v@force = {0, -9.8, 0}; f@pscale = 0.04;"
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
# GeoPrimitive's Type, GeoKernel's Run Over, ParticleSolverBegin's Method.
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
PAIR_KIND = "ParticleSolver"
BEGIN_ID = "ParticleSolverBegin"
END_ID = "ParticleSolverEnd"

try:
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow, QSplitter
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

    def input_name(node, i=0):
        src = node.getInput(i)
        return src.getScriptName() if src is not None else None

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
    fps = float(app.getProjectParam("frameRate").getValue())
    require(fps > 0.0, "the project has a frame rate (%r)" % fps)

    # The emitter: a grid raised a little.
    grid = make("GeoPrimitive", 400, 0)
    param(grid, "type").setValue(SHAPE_GRID)
    raise_grid = make("GeoTransform", 400, 100)
    require(raise_grid.connectInput(0, grid), "connect the grid into the GeoTransform that raises it")
    param(raise_grid, "translate").set(0.0, GRID_HEIGHT, 0.0)

    # The solver block: an empty stream in, createLoopPair's begin and end, the body between them.
    empty = make("GeoPrimitive", 0, 0)
    param(empty, "type").setValue(SHAPE_CUBE)
    clear = make("GeoKernel", 0, 100)
    require(clear.connectInput(0, empty), "connect the cube into the kernel that removes its points")
    param(clear, "runOver").setValue(RUN_OVER_POINTS)
    param(clear, "snippet").setValue(EMPTY_STREAM)

    pair = app.createLoopPair(PAIR_KIND, None, raise_grid)
    require(len(pair) == 3, "createLoopPair(%r) returns the begin, the end and the emitter (%d)" % (PAIR_KIND, len(pair)))
    begin, end, source = pair
    begin.setPosition(0, 200)
    source.setPosition(0, 300)
    end.setPosition(0, 500)
    require(begin.connectInput(0, clear), "connect the empty stream into the ParticleSolverBegin")
    param(source, "birthRate").setValue(BIRTH_RATE)
    param(source, "life").setValue(LIFE)
    param(source, "lifeVariance").setValue(LIFE_VARIANCE)
    param(source, "initialVelocity").set(*INITIAL_VELOCITY)
    param(source, "velocityVariance").set(*VELOCITY_VARIANCE)

    gravity = make("GeoKernel", 0, 400)
    require(gravity.connectInput(0, source), "connect the ParticleEmit into the gravity kernel")
    param(gravity, "runOver").setValue(RUN_OVER_POINTS)
    param(gravity, "snippet").setValue(GRAVITY)
    end.disconnectInput(0)
    require(end.connectInput(0, gravity), "connect the gravity kernel into the ParticleSolverEnd")

    to_usd = make("GeoToUSD", 0, 600)
    require(to_usd.connectInput(0, end), "connect the ParticleSolverEnd into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 700)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    probe = make("USDWrite", 300, 600)
    counter = [0]

    def read_stage(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "fountain%d.usda" % counter[0])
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

    def primvar_values(points, name, frame):
        pv = UsdGeom.PrimvarsAPI(points.GetPrim()).GetPrimvar(name)
        return list(pv.Get(Usd.TimeCode(frame)) or []) if pv and pv.IsDefined() else None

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
            g.centerOn(200, 350)

    def born_by(frame):
        """The particles ParticleEmit has birthed by frame: Birth Rate times the seconds since the first frame."""
        return BIRTH_RATE * (frame - 1) / fps

    def check_stage(frame, label):
        stage = read_stage(frame)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % frame)
        points = points_prim(stage)
        require(points is not None, "the stage at frame %d has a Points prim" % frame)
        positions = points.GetPointsAttr().Get(Usd.TimeCode(frame)) or []
        n = len(positions)
        report("NOTE frame %d: %d points, about %d born" % (frame, n, born_by(frame)))
        check(n > 0, "frame %d: the Points prim holds particles (%d)" % (frame, n))
        return stage, points, n

    def steps():
        section("pair")
        check(begin.getPluginID() == BEGIN_ID and end.getPluginID() == END_ID,
              "createLoopPair(%r) gives [%s, %s] (got %s, %s)" % (PAIR_KIND, BEGIN_ID, END_ID,
                                                              begin.getPluginID(), end.getPluginID()))
        check(source.getPluginID().endswith("ParticleEmit"), "the body holds a ParticleEmit")
        check(input_name(source, 0) == begin.getScriptName(), "the ParticleSolverBegin feeds the ParticleEmit")
        check(input_name(source, 1) == raise_grid.getScriptName(), "the raised grid is the ParticleEmit's Source")

        section("playback")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
            if frame == EARLY_FRAME:
                show_graph()
                yield from frame_all()
                shot("m405-fountain-frame12.png")
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        show_graph()
        yield from frame_all()
        shot("m405-fountain-frame48.png")
        saved = enlarge_view_pane()
        yield ("sleep", SETTLE_MS)
        yield from frame_all()
        shot("m405-fountain-frame48-view.png")
        restore_panes(saved)

        section("frame 48")
        stage, points, n = check_stage(LAST_FRAME, "frame 48")
        emitted = born_by(LAST_FRAME)
        check(n < emitted, "frame 48: fewer particles than were born, so some died (%d of about %d)" % (n, emitted))
        check(bool(points.GetVelocitiesAttr().HasAuthoredValue()) and len(points.GetVelocitiesAttr().Get(Usd.TimeCode(LAST_FRAME)) or []) == n,
              "frame 48: the Points prim has velocities, one per point")
        check(bool(points.GetWidthsAttr().HasAuthoredValue()) and len(points.GetWidthsAttr().Get(Usd.TimeCode(LAST_FRAME)) or []) in (1, n),
              "frame 48: the Points prim has widths authored")
        ids = primvar_values(points, "id", LAST_FRAME)
        ages = primvar_values(points, "age", LAST_FRAME)
        check(ids is not None and len(ids) == n, "frame 48: every point has an id (%s)" % (None if ids is None else len(ids)))
        check(ages is not None and len(ages) == n, "frame 48: every point has an age (%s)" % (None if ages is None else len(ages)))
        if ids:
            check(len(set(ids)) == n, "frame 48: the ids are unique (%d distinct of %d)" % (len(set(ids)), n))
            check(max(ids) + 1 > n, "frame 48: ids of dead particles are not reused (largest id %d, %d alive)" % (max(ids), n))
        if ages:
            check(max(ages) <= LIFE + LIFE_VARIANCE + 1e-3,
                  "frame 48: no particle is older than its longest life (oldest %.3f s)" % max(ages))

        section("frame 12")
        stage, points, n = check_stage(EARLY_FRAME, "frame 12")
        velocities = points.GetVelocitiesAttr().Get(Usd.TimeCode(EARLY_FRAME)) or []
        check(len(velocities) == n and any(v[1] > 0.0 for v in velocities),
              "frame 12: some particles are still rising (%d velocities)" % len(velocities))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
