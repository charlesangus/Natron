"""Particles falling onto an animated sphere over a ground plane, in the GUI: ParticleCollide inside a particle solver block.

Graph: an empty point stream -> ParticleSolverBegin -> ParticleEmit (Source: a grid raised
well above the sphere; built with the block by app.createLoopPair("ParticleSolver", None, grid)) -> GeoKernel (gravity) -> ParticleCollide (Collision Geometry: a sphere moved along
X by an animated GeoTransform; Ground Plane on) -> GeoKernel (remembers which particles have hit
anything, and whether it was the sphere or the ground) -> ParticleSolverEnd -> GeoKernel (colours
particles that have hit) -> GeoMerge with a ground grid, drawn for the view -> GeoToUSD -> Viewer1.
For the view, the moving sphere and the emitter grid are merged, given a light colour and put on the
scene under /collider by a second GeoToUSD, the first one's Scene input. The stage is read by flattening the GeoToUSD to a .usda through a probe USDWrite and
opening it with pxr.

Checks:
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the scene view with no
    error;
  - frame 48 stage: a Points prim holds particles, each with the persistent hit flags as primvars;
  - no particle is below the ground plane (the particle size and a small tolerance allowed);
  - no particle is inside the sphere at its frame 48 position (distance from its centre at least the
    radius less a tolerance for the polygons and voxels);
  - some particles have hit the sphere and some the ground;
  - ParticleCollide disabled: particles fall below the ground, and with it enabled again none do.
Screenshot: m407-particle-collide-frame48-view.png in $NATRON_GUI_TEST_OUT, with the scene view enlarged
and framed on /collider: the sphere and the emitter above it, with the coloured particles between.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m407_particle_collide.py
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
BIRTH_RATE = 400.0
LIFE = 2.0
LIFE_VARIANCE = 0.2
VELOCITY_VARIANCE = (0.3, 0.3, 0.3)
GRID_HEIGHT = 3.0
GRAVITY = "v@force += {0, -9.8, 0}; f@pscale = 0.04;"
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
TRACK_HITS = ("if (i@hitnum > 0) { i@everhit = 1; if (v@hitpos.y > 0.2) { i@onsphere = 1; } else { i@onground = 1; } }")
COLOUR = "v@Cd = i@everhit > 0 ? {1, 0.2, 0.1} : {0.2, 0.5, 1};"
COLLIDER_COLOUR = "v@Cd = {0.85, 0.85, 0.8};"
COLLIDER_ROOT = "/collider"
SPHERE_RADIUS = 0.5
SPHERE_Y = 1.0
SPHERE_X_START = -0.6
SPHERE_X_END = 0.6
GROUND_Y = 0.0
GROUND_SIZE = 4.0
PSCALE = 0.04
GROUND_TOLERANCE = PSCALE + 0.05
SPHERE_TOLERANCE = 0.1
# GeoPrimitive's Type, GeoKernel's Run Over, ParticleSolverBegin's Method.
SHAPE_GRID = 1
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
RUN_OVER_POINTS = 0
PAIR_KIND = "ParticleSolver"
BEGIN_ID = "ParticleSolverBegin"
END_ID = "ParticleSolverEnd"

try:
    from PySide6.QtCore import Q_ARG, QMetaObject, QPoint, Qt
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

    # The emitter: a grid raised above the sphere.
    grid = make("GeoPrimitive", 400, 0)
    param(grid, "type").setValue(SHAPE_GRID)
    raise_grid = make("GeoTransform", 400, 100)
    require(raise_grid.connectInput(0, grid), "connect the grid into the GeoTransform that raises it")
    param(raise_grid, "translate").set(0.0, GRID_HEIGHT, 0.0)

    # The collider: a sphere moved along X over the shot by keyframes.
    ball = make("GeoPrimitive", 800, 0)
    param(ball, "type").setValue(SHAPE_SPHERE)
    param(ball, "sphereRadius").setValue(SPHERE_RADIUS)
    mover = make("GeoTransform", 800, 100)
    require(mover.connectInput(0, ball), "connect the sphere into the GeoTransform that moves it")
    translate = param(mover, "translate")
    for frame, x in ((1, SPHERE_X_START), (LAST_FRAME, SPHERE_X_END)):
        translate.setValueAtTime(x, frame, 0)
        translate.setValueAtTime(SPHERE_Y, frame, 1)
        translate.setValueAtTime(0.0, frame, 2)

    # The ground, drawn for the view only.
    floor = make("GeoPrimitive", 1200, 0)
    param(floor, "type").setValue(SHAPE_GRID)
    param(floor, "gridSize").set(GROUND_SIZE, GROUND_SIZE)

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
    require(source.getPluginID().endswith("ParticleEmit"), "createLoopPair builds a ParticleEmit (%s)" % source.getPluginID())
    begin.setPosition(0, 200)
    source.setPosition(0, 300)
    end.setPosition(0, 700)
    require(begin.connectInput(0, clear), "connect the empty stream into the ParticleSolverBegin")
    param(source, "birthRate").setValue(BIRTH_RATE)
    param(source, "life").setValue(LIFE)
    param(source, "lifeVariance").setValue(LIFE_VARIANCE)
    param(source, "initialVelocity").set(0.0, 0.0, 0.0)
    param(source, "velocityVariance").set(*VELOCITY_VARIANCE)

    gravity = make("GeoKernel", 0, 400)
    require(gravity.connectInput(0, source), "connect the ParticleEmit into the gravity kernel")
    param(gravity, "runOver").setValue(RUN_OVER_POINTS)
    param(gravity, "snippet").setValue(GRAVITY)

    collide = make("ParticleCollide", 0, 500)
    require(collide.connectInput(0, gravity), "connect the gravity kernel into the ParticleCollide's Particles input")
    require(collide.connectInput(1, mover), "connect the moving sphere into the ParticleCollide's Collision Geometry input")
    param(collide, "groundPlane").setValue(True)
    param(collide, "groundPosition").set(0.0, GROUND_Y, 0.0)

    track = make("GeoKernel", 0, 600)
    require(track.connectInput(0, collide), "connect the ParticleCollide into the hit-tracking kernel")
    param(track, "runOver").setValue(RUN_OVER_POINTS)
    param(track, "snippet").setValue(TRACK_HITS)
    end.disconnectInput(0)
    require(end.connectInput(0, track), "connect the hit-tracking kernel into the ParticleSolverEnd")

    colour = make("GeoKernel", 0, 800)
    require(colour.connectInput(0, end), "connect the ParticleSolverEnd into the colouring kernel")
    param(colour, "runOver").setValue(RUN_OVER_POINTS)
    param(colour, "snippet").setValue(COLOUR)

    merge = make("GeoMerge", 0, 900)
    require(merge.connectInput(0, colour), "connect the coloured particles into the GeoMerge")
    require(merge.connectInput(1, floor), "connect the ground grid into the GeoMerge")

    # The sphere and the emitter, light against the particles, on the scene under their own prim so
    # that the view can be framed on them.
    collider_merge = make("GeoMerge", 800, 800)
    require(collider_merge.connectInput(0, mover), "connect the moving sphere into the collider GeoMerge")
    require(collider_merge.connectInput(1, raise_grid), "connect the emitter grid into the collider GeoMerge")
    shade = make("GeoKernel", 800, 900)
    require(shade.connectInput(0, collider_merge), "connect the collider GeoMerge into the kernel that colours it")
    param(shade, "runOver").setValue(RUN_OVER_POINTS)
    param(shade, "snippet").setValue(COLLIDER_COLOUR)
    collider_scene = make("GeoToUSD", 800, 1000)
    require(collider_scene.connectInput(0, shade), "connect the coloured collider into its GeoToUSD")
    param(collider_scene, "pathPrefix").setValue(COLLIDER_ROOT)

    scene = make("GeoToUSD", 0, 1000)
    require(scene.connectInput(0, merge), "connect the GeoMerge into the GeoToUSD")
    require(scene.connectInput(1, collider_scene), "connect the collider's scene into the GeoToUSD's Scene input")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 1100)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    probe = make("USDWrite", 300, 1000)
    counter = [0]

    def read_stage(frame):
        """Flattens the scene at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "collide%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, scene), "connect the probe writer to the scene")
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
        require(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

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

    def frame_collider():
        """Frames the scene view on the sphere and the emitter (F on /collider), then clears the selection.

        Sent twice, as frame_all does, so that a request served against a still-syncing stage is replaced.
        """
        for _ in range(2):
            v = view()
            win = v.window()
            win.activateWindow()
            v.setFocus()
            QMetaObject.invokeMethod(v, "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", [COLLIDER_ROOT]))
            QApplication.processEvents()
            QTest.keyClick(v, Qt.Key_F)
            QApplication.processEvents()
            v.update()
            yield ("sleep", SETTLE_MS)
            yield ("until", scene_drawn, POLL_TIMEOUT_S)
        QMetaObject.invokeMethod(view(), "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", []))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        report("NOTE free camera framed on %s (pivot xyz, distance, azimuth, elevation, fovY): %r"
               % (COLLIDER_ROOT, view().property("natronSceneFreeCamera")))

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
            g.centerOn(200, 450)

    def check_stage(frame):
        stage = read_stage(frame)
        require(stage is not None, "the scene flattens to a stage at frame %d" % frame)
        points = points_prim(stage)
        require(points is not None, "the stage at frame %d has a Points prim" % frame)
        positions = list(points.GetPointsAttr().Get(Usd.TimeCode(frame)) or [])
        report("NOTE frame %d: %d points" % (frame, len(positions)))
        check(len(positions) > 0, "frame %d: the Points prim holds particles (%d)" % (frame, len(positions)))
        return stage, points, positions

    def below_ground(positions):
        return [p for p in positions if p[1] < GROUND_Y - GROUND_TOLERANCE]

    def steps():
        section("playback")
        require(viewer.connectInput(0, scene), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        show_graph()
        yield from frame_all()
        saved = enlarge_view_pane()
        yield ("sleep", SETTLE_MS)
        yield from frame_collider()
        shot("m407-particle-collide-frame48-view.png")
        restore_panes(saved)

        section("frame 48")
        stage, points, positions = check_stage(LAST_FRAME)
        n = len(positions)
        low = below_ground(positions)
        check(not low, "frame 48: no particle is below the ground plane (%d of %d, lowest y %.3f)"
              % (len(low), n, min(p[1] for p in positions)))
        cx = float(translate.getValueAtTime(LAST_FRAME, 0))
        cy = float(translate.getValueAtTime(LAST_FRAME, 1))
        cz = float(translate.getValueAtTime(LAST_FRAME, 2))
        report("NOTE sphere centre at frame 48: (%.3f, %.3f, %.3f)" % (cx, cy, cz))
        inside = [p for p in positions
                  if ((p[0] - cx) ** 2 + (p[1] - cy) ** 2 + (p[2] - cz) ** 2) ** 0.5 < SPHERE_RADIUS - SPHERE_TOLERANCE]
        check(not inside, "frame 48: no particle is inside the sphere (%d of %d)" % (len(inside), n))

        everhit = primvar_values(points, "everhit", LAST_FRAME)
        on_sphere = primvar_values(points, "onsphere", LAST_FRAME)
        on_ground = primvar_values(points, "onground", LAST_FRAME)
        check(everhit is not None and len(everhit) == n,
              "frame 48: every point has an everhit flag (%s)" % (None if everhit is None else len(everhit)))
        check(on_sphere is not None and on_ground is not None,
              "frame 48: the sphere and ground hit flags are primvars")
        if everhit:
            hit = sum(1 for v in everhit if v)
            check(0 < hit, "frame 48: some particles have hit something (%d of %d)" % (hit, n))
        if on_sphere:
            check(any(on_sphere), "frame 48: some particles hit the sphere (%d)" % sum(1 for v in on_sphere if v))
        if on_ground:
            check(any(on_ground), "frame 48: some particles hit the ground (%d)" % sum(1 for v in on_ground if v))

        section("disabled")
        param(collide, "disableNode").setValue(True)
        stage, points, positions = check_stage(LAST_FRAME)
        low = below_ground(positions)
        check(len(low) > 0, "ParticleCollide disabled: particles fall below the ground (%d of %d)" % (len(low), len(positions)))
        param(collide, "disableNode").setValue(False)
        stage, points, positions = check_stage(LAST_FRAME)
        low = below_ground(positions)
        check(not low, "ParticleCollide enabled again: no particle is below the ground (%d of %d)" % (len(low), len(positions)))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
