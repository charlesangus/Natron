"""A PyroFieldWrangle chained after a PyroBuoyancy on a PyroSolver's Forces input swirls the rising smoke.

Graph: GeoPrimitive sphere -> PyroSource -> VolumeRasterizeAttributes (density temperature) -> PyroSolver, with
PyroBuoyancy -> PyroFieldWrangle on Forces, its snippet adding a swirl about the z axis to vel, then the solver into a
VolumeVisualize with Guides Only on and into a VDBConvert meshing the density at ISOVALUE, each shown in Viewer1 in turn. Solved on the
CPU: it is deterministic and needs no device. The bounds compared are those of the geometry the 3D view draws
(natronGeoBounds).

Checks at frame LAST_FRAME:
  - every frame up to it solves and draws without error, and the PyroFieldWrangle shows no message;
  - the isosurface of the density moves by more than half a voxel when the snippet becomes one that leaves the
    fields as they are.
Screenshot, taken after framing the scene: m890_pyro_wrangle_plume.png (a Plane slice of the swirled density).

Usage: Tests/gui/run-gui-test.sh Tests/gui/m890_pyro_wrangle.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 720
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 12
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
MODE_PLANE = 0
MODE_BOUNDS = 3
AXIS_Z = 2
CONVERT_TO_POLYGONS = 0
ISOVALUE = 0.1
# About the z axis through the origin, below the rising plume, so the swirl bends it sideways.
SWIRL_SNIPPET = "@vel += set(-@P.y, @P.x, 0) * 6 * @TimeInc;"
NO_OP_SNIPPET = "@density += 0;"
# The smoke starts 1 across, so a slice through it is far wider than this.
MIN_EXTENT = 0.3
FLAT = 1e-6

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, viewer_up

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SHAPE_SPHERE)
    param(sphere, "sphereRadius").setValue(SPHERE_RADIUS)
    source = make("PyroSource", 0, 100)
    require(source.connectInput(0, sphere), "connect the GeoPrimitive into the PyroSource")
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("density temperature")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)
    buoyancy = make("PyroBuoyancy", 200, 100)
    wrangle = make("PyroFieldWrangle", 200, 200)
    require(wrangle.connectInput(0, buoyancy), "connect the PyroBuoyancy into the PyroFieldWrangle")
    snippet = param(wrangle, "snippet")
    snippet.setValue(SWIRL_SNIPPET)
    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, wrangle), "connect the PyroFieldWrangle into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    visualize = make("VolumeVisualize", 0, 400)
    require(visualize.connectInput(0, solver), "connect the PyroSolver into the VolumeVisualize")
    param(visualize, "guidesOnly").setValue(True)
    param(visualize, "group").setValue("density")
    mode = param(visualize, "mode")
    mode.setValue(MODE_BOUNDS)
    param(visualize, "planeAxis").setValue(AXIS_Z)
    param(visualize, "planeOffset").setValue(0.5)
    iso = make("VDBConvert", 200, 400)
    require(iso.connectInput(0, solver), "connect the PyroSolver into the VDBConvert")
    param(iso, "group").setValue("density")
    param(iso, "convertTo").setValue(CONVERT_TO_POLYGONS)
    param(iso, "fogIsovalue").setValue(ISOVALUE)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 500)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    # Wrappers of the widgets found on the way are kept alive: a child wrapper dies with its parent's.
    _held = []

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            _held.append(top)
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    _held.append(v)
                    return v
        return None

    def prop(name):
        # The viewport can be rebuilt while the graph evaluates, so it is looked up on every read and
        # asked to publish its bounds each time, never once.
        try:
            v = view()
            if v is None:
                return None
            v.setProperty("natronGeoPublishBounds", True)
            return v.property(name)
        except RuntimeError:
            return None

    def bounds():
        b = prop("natronGeoBounds")
        if not b or len(b) != 6:
            return None
        return [float(x) for x in b]

    def extents(b):
        return [b[i + 3] - b[i] for i in range(3)]

    def solid(b):
        return b is not None and all(x > 0.0 for x in extents(b))

    def flat_slice(b):
        if b is None:
            return False
        e = extents(b)
        return e[2] < FLAT and e[0] > MIN_EXTENT and e[1] > MIN_EXTENT

    def show(frame):
        py_viewer.seek(frame)
        ok = yield ("until", lambda: prop("natronGeoFrame") == frame and solid(bounds())
                    and not prop("natronSceneError"), POLL_TIMEOUT_S)
        check(ok, "the 3D view shows the density box at frame %d (%r)" % (frame, prop("natronSceneError")))

    def settle(label, ready):
        ok = yield ("until", lambda: ready(bounds()) and not prop("natronSceneError"), POLL_TIMEOUT_S)
        report("NOTE %s: bounds %r, error %r" % (label, prop("natronGeoBounds"), prop("natronSceneError")))
        return ok

    def framed_bounds():
        v = view()
        value = v.property("natronSceneFramedBounds") if v is not None else None
        if not value or len(value) != 6:
            return None
        return [float(x) for x in value]

    def frame_scene(label):
        # The view frames itself only on the first geometry it gets, so every shot frames what it shows.
        view().setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(view(), "frameScene")
        ok = yield ("until", lambda: framed_bounds() is not None and not prop("natronSceneError"), POLL_TIMEOUT_S)
        check(ok, "the 3D view frames %s (%r)" % (label, prop("natronSceneError")))
        yield ("sleep", SETTLE_MS)

    def steps():
        section("viewer")
        require(viewer.connectInput(0, visualize), "connect the Viewer to the VolumeVisualize")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view is up")

        section("solve")
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
        report("NOTE frames 1 to %d solved in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        message = wrangle.getPersistentMessage() or ""
        check(message == "", "the PyroFieldWrangle shows no message (got %r)" % message)
        mode.setValue(MODE_PLANE)
        ok = yield from settle("a slice of the density", flat_slice)
        check(ok, "VolumeVisualize draws a slice of the swirled density")
        yield from frame_scene("the density slice")
        shot("m890_pyro_wrangle_plume.png")

        section("no-op snippet")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, iso), "connect the Viewer to the VDBConvert")
        ok = yield from settle("the density isosurface", solid)
        require(ok, "VDBConvert meshes the swirled density at %g" % ISOVALUE)
        swirled = bounds()
        snippet.setValue(NO_OP_SNIPPET)
        ok = yield from settle("the no-op snippet", lambda b: solid(b) and b != swirled)
        plain = bounds()
        moved = max(abs(a - b) for a, b in zip(swirled, plain)) if ok else 0.0
        check(moved > 0.5 * VOXEL_SIZE,
              "the density isosurface with the no-op snippet (%r) is more than half a voxel from the swirled one (%r)"
              % (plain, swirled))
        message = wrangle.getPersistentMessage() or ""
        check(message == "", "the PyroFieldWrangle shows no message with the no-op snippet (got %r)" % message)
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
