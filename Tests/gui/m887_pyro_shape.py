"""A PyroDisturb with Export Guide Field on, chained after a PyroBuoyancy on a PyroSolver's Forces input, shapes the
smoke and adds its guide to the solver's output.

Graph: GeoPrimitive sphere -> PyroSource -> VolumeRasterizeAttributes (density temperature) -> PyroSolver, with
PyroBuoyancy -> PyroDisturb on Forces, then the solver into a VolumeVisualize with Guides Only on, shown in Viewer1.
Solved on the CPU: it is deterministic and needs no device. The bounds compared are those of the geometry the 3D view
draws (natronGeoBounds), so of what VolumeVisualize draws for its Group.

Checks at frame LAST_FRAME:
  - the output holds <PyroDisturb script name>_guide: a Group matching nothing draws nothing, and that Group draws a
    slice in Plane mode;
  - the bounds of the density box with Disturb's Amount at 0 differ from those with it on.
Screenshots: m887_pyro_shape_density.png and m887_pyro_shape_guide.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m887_pyro_shape.py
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
DISTURB_AMOUNT = 8.0
MODE_PLANE = 0
MODE_BOUNDS = 3
AXIS_Z = 2
NO_GRID = "noSuchGrid"
# The smoke starts 1 across, so a guide slice through it is far wider than this.
MIN_EXTENT = 0.3
FLAT = 1e-6

try:
    import faulthandler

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
    disturb = make("PyroDisturb", 200, 200)
    require(disturb.connectInput(0, buoyancy), "connect the PyroBuoyancy into the PyroDisturb")
    amount = param(disturb, "amount")
    amount.setValue(DISTURB_AMOUNT)
    param(disturb, "exportGuideField").setValue(True)
    guide = disturb.getScriptName() + "_guide"
    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, disturb), "connect the PyroDisturb into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    visualize = make("VolumeVisualize", 0, 400)
    require(visualize.connectInput(0, solver), "connect the PyroSolver into the VolumeVisualize")
    param(visualize, "guidesOnly").setValue(True)
    group = param(visualize, "group")
    group.setValue("density")
    mode = param(visualize, "mode")
    mode.setValue(MODE_BOUNDS)
    param(visualize, "planeAxis").setValue(AXIS_Z)
    param(visualize, "planeOffset").setValue(0.5)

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
        yield ("sleep", SETTLE_MS)
        disturbed = bounds()
        require(solid(disturbed), "the disturbed density has bounds at frame %d" % LAST_FRAME)
        report("NOTE disturbed density bounds %r" % disturbed)
        shot("m887_pyro_shape_density.png")

        section("guide")
        group.setValue(NO_GRID)
        ok = yield from settle("a Group matching nothing", lambda b: b is None)
        check(ok, "a Group matching nothing draws nothing")
        group.setValue(guide)
        mode.setValue(MODE_PLANE)
        ok = yield from settle(guide, flat_slice)
        check(ok, "the PyroSolver output holds %s: VolumeVisualize draws a slice of it" % guide)
        message = visualize.getPersistentMessage() or ""
        check(message == "", "VolumeVisualize leaves no warning on the guide (got %r)" % message)
        yield ("sleep", SETTLE_MS)
        shot("m887_pyro_shape_guide.png")

        section("amount 0")
        group.setValue("density")
        mode.setValue(MODE_BOUNDS)
        ok = yield from settle("the density box again", lambda b: b == disturbed)
        check(ok, "the density box comes back to its disturbed bounds")
        amount.setValue(0.0)
        ok = yield from settle("Amount 0", lambda b: solid(b) and b != disturbed)
        check(ok, "the density bounds with Amount at 0 (%r) differ from those with it at %g (%r)"
              % (bounds(), DISTURB_AMOUNT, disturbed))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
