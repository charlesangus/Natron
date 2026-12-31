"""The particle solver as a user first builds it, on every default, viewed straight from its ParticleSolverEnd.

Graph: app.createLoopPair("ParticleSolver", None, grid) builds ParticleSolver1Begin with nothing into it,
a ParticleEmit (Emission Type Points, every other control on its default) fed the default
GeoPrimitive grid on its Source input, and ParticleSolver1End; a ParticleForce on its defaults goes
between the emitter and the End; Viewer1 is connected straight to the ParticleSolverEnd. The scene view keeps its default camera: nothing frames it.

The scene view publishes no count of the points it draws, so what it draws is measured in pixels:
the pixels of the scene view's area unlike its most common colour, less those of frame 1, when no
particle is born yet.

Checks:
  - build: the pair is named ParticleSolver1Begin and ParticleSolver1End, and the emitter sits between them;
  - playback: frames 1 to LAST_FRAME are each shown in the scene view with no error;
  - frame 48: the ParticleSolverEnd's stream, flattened through a probe GeoToUSD and USDWrite, holds
    points, and the scene view draws clearly more than at frame 1;
  - a body node: with frames 1 to 48 kept by the loop, the viewer moved to the ParticleForce at frame
    SECOND_FRAME shows the cached simulation state at that frame: about what the ParticleSolverEnd
    drew there, non-empty, and markedly more than it drew at frame 2, when few particles were alive.
Screenshots: m405-user-path-frame1.png, m405-user-path-frame48.png and
m405-user-path-particleforce24.png in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m405_user_path.py
"""
import os
import sys
import time
import traceback
from collections import Counter

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 48
SECOND_FRAME = 24
# GeoPrimitive's Type and ParticleEmit's Emission Type.
SHAPE_GRID = 1
EMISSION_POINTS = 0
PAIR_KIND = "ParticleSolver"
# A pixel this far from the background colour, in any channel, is drawn.
COLOUR_TOLERANCE = 24
# Fewer pixels than this over frame 1's is not clearly more.
CLEARLY_MORE_PIXELS = 100
# The body node's drawing against the ParticleSolverEnd's at the same frame, and against frame 2's.
SAME_FRAME_SHARE = 0.5
CACHED_STATE_FACTOR = 1.5

try:
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication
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

    def drawn_pixels():
        """The pixels of the scene view's area on screen further than COLOUR_TOLERANCE from its most
        common colour."""
        QApplication.processEvents()
        v = view()
        if v is None:
            return 0
        corner = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0, corner.x(), corner.y(), v.width(), v.height()).toImage()
        image = image.convertToFormat(QImage.Format_RGB32)
        width, height = image.width(), image.height()
        if width == 0 or height == 0:
            return 0
        raw = bytes(image.constBits())
        stride = image.bytesPerLine()
        colours = Counter()
        for row in range(height):
            line = memoryview(raw)[row * stride:row * stride + 4 * width].cast("I")
            colours.update(line)
        background = colours.most_common(1)[0][0]

        def far(colour):
            return any(abs(((colour >> s) & 0xFF) - ((background >> s) & 0xFF)) > COLOUR_TOLERANCE for s in (0, 8, 16))

        return sum(count for colour, count in colours.items() if far(colour))

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    grid = make("GeoPrimitive", 300, 0)
    param(grid, "type").setValue(SHAPE_GRID)

    pair = app.createLoopPair(PAIR_KIND, None, grid)
    require(len(pair) == 3, "createLoopPair(%r) returns the begin, the end and the emitter (%d)" % (PAIR_KIND, len(pair)))
    begin, end, source = pair
    check(begin.getScriptName() == "ParticleSolver1Begin" and end.getScriptName() == "ParticleSolver1End",
          "createLoopPair names the pair ParticleSolver1Begin and ParticleSolver1End (%s, %s)"
          % (begin.getScriptName(), end.getScriptName()))
    require(source.getPluginID().endswith("ParticleEmit"), "createLoopPair builds a ParticleEmit (%s)" % source.getPluginID())
    begin.setPosition(0, 0)
    source.setPosition(0, 150)
    end.setPosition(0, 400)
    param(source, "emissionType").setValue(EMISSION_POINTS)

    force = make("ParticleForce", 0, 270)
    require(force.connectInput(0, source), "connect the ParticleEmit into the ParticleForce")
    end.disconnectInput(0)
    require(end.connectInput(0, force), "connect the ParticleForce into the ParticleSolverEnd")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 550)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def show(frame, label):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        v = view()
        check(ok, "%s: the scene view shows frame %d (%r)" % (label, frame, v.property("natronSceneError") if v else None))

    def settle():
        v = view()
        if v is not None:
            v.update()
        yield ("sleep", SETTLE_MS)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)

    def end_points(frame):
        """The points of the ParticleSolverEnd's stream at frame, flattened to a .usda through a probe."""
        to_usd = make("GeoToUSD", 300, 500)
        require(to_usd.connectInput(0, end), "connect the ParticleSolverEnd into the probe GeoToUSD")
        probe = make("USDWrite", 300, 600)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        path = os.path.join(work_dir, "user-path%d.usda" % frame)
        if os.path.exists(path):
            os.remove(path)
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        app.renderBlocking(probe, frame, frame)
        stage = Usd.Stage.Open(path) if os.path.isfile(path) else None
        require(stage is not None, "the probe flattens the ParticleSolverEnd to a stage at frame %d" % frame)
        for prim in stage.Traverse():
            if prim.IsA(UsdGeom.Points):
                return len(UsdGeom.Points(prim).GetPointsAttr().Get(Usd.TimeCode(frame)) or [])
        return 0

    def steps():
        section("playback")
        require(viewer.connectInput(0, end), "connect the Viewer to the ParticleSolverEnd")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        drawn = {}
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame, "ParticleSolverEnd")
            if frame in (1, 2, SECOND_FRAME, LAST_FRAME):
                yield from settle()
                drawn[frame] = drawn_pixels()
                if frame in (1, LAST_FRAME):
                    shot("m405-user-path-frame%d.png" % frame)
        report("NOTE ParticleSolverEnd drawn pixels by frame: %r" % (drawn,))

        section("frame 48")
        more = {f: drawn[f] - drawn[1] for f in drawn}
        check(more[LAST_FRAME] > CLEARLY_MORE_PIXELS,
              "frame 48: the scene view draws clearly more than at frame 1 (%d pixels more)" % more[LAST_FRAME])

        section("a body node")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, force), "connect the Viewer to the ParticleForce")
        yield from show(SECOND_FRAME, "ParticleForce")
        yield from settle()
        body = drawn_pixels() - drawn[1]
        shot("m405-user-path-particleforce%d.png" % SECOND_FRAME)
        report("NOTE ParticleForce at frame %d: %d pixels over frame 1; ParticleSolverEnd: %d there, %d at frame 2"
               % (SECOND_FRAME, body, more[SECOND_FRAME], more[2]))
        check(body >= SAME_FRAME_SHARE * more[SECOND_FRAME],
              "the ParticleForce at frame %d draws about what the ParticleSolverEnd drew there (%d against %d pixels)"
              % (SECOND_FRAME, body, more[SECOND_FRAME]))
        check(body > 0 and body > CACHED_STATE_FACTOR * more[2],
              "the ParticleForce at frame %d shows the cached sim state, markedly more than at frame 2 (%d against %d pixels)"
              % (SECOND_FRAME, body, more[2]))

        section("ParticleSolverEnd stream")
        n = end_points(LAST_FRAME)
        report("NOTE frame %d: %d points" % (LAST_FRAME, n))
        check(n > 0, "frame %d: the ParticleSolverEnd's stream holds particles (%d)" % (LAST_FRAME, n))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
