"""Stencil Field on the Pyro microsolvers and Visualize Filter Strength on PyroSolver, in the panel and in a solve.

A fresh PyroBuoyancy, PyroWind, PyroFieldForce and PyroDiffuse each carry a Stencil Field knob, labelled so and empty by
default, and PyroSolver carries Visualize Filter Strength, off by default; the script toggles each and reads it back.

Then a sphere of density and temperature is sourced at frame 1 only into a CPU PyroSolver with a PyroBuoyancy on its
Forces input. A VolumeWrangle caps the sourced density at DENSITY_CAP, below the stencil's threshold of 1/2. The solver
filters at Hourglass Amount FILTER_AMOUNT everywhere alike and outputs the filterStrength guide. Solved to LAST_FRAME
without a stencil, buoyancy lifts the top of the smoke, read from the world bounds the 3D view frames
(natronSceneFramedBounds). A VolumeVisualize in Plane mode on Group filterStrength then draws a slice as wide as the
smoke and flat along Z, from the geometry bounds the 3D view publishes (natronGeoBounds), and leaves no warning.
Saves m1075_pyro_filter_strength_plane.png.

Last, the PyroBuoyancy's Stencil Field is set to density, which the cap keeps closed everywhere, and the same frames
are solved again: the top of the smoke must stay where it was at frame 1.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 900
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 24
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
RANGE_TYPE_FRAME_RANGE = 1
DENSITY_CAP = 0.4
FILTER_AMOUNT = 0.5
MODE_PLANE = 0
AXIS_Z = 2
# The smoke is a voxel or more across the sphere's 1, so its slice is far wider than this.
MIN_EXTENT = 0.5
FLAT = 1e-6
# A voxel: less than that could be the rounding of the bounds to the voxel lattice.
MIN_SHIFT = VOXEL_SIZE
STENCIL_KNOB = "stencilField"
STENCIL_LABEL = "Stencil Field"
VISUALIZE_KNOB = "visualizeFilterStrength"
VISUALIZE_LABEL = "Visualize Filter Strength"
GUIDE = "filterStrength"

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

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

    fresh = [make(plugin_id, 600 + 150 * i, 0)
             for i, plugin_id in enumerate(("PyroBuoyancy", "PyroWind", "PyroFieldForce", "PyroDiffuse"))]

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SHAPE_SPHERE)
    param(sphere, "sphereRadius").setValue(SPHERE_RADIUS)
    source = make("PyroSource", 0, 100)
    require(source.connectInput(0, sphere), "connect the GeoPrimitive into the PyroSource")
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("density temperature")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)
    cap = make("VolumeWrangle", 0, 300)
    require(cap.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the VolumeWrangle")
    param(cap, "snippet").setValue("if (@density > %g) { @density = %g; }" % (DENSITY_CAP, DENSITY_CAP))

    buoyancy = make("PyroBuoyancy", 200, 300)

    solver = make("PyroSolver", 0, 400)
    require(solver.connectInput(0, cap), "connect the VolumeWrangle into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, buoyancy), "connect the PyroBuoyancy into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    param(solver, "limitSourceRange").setValue(True)
    param(solver, "rangeType").setValue(RANGE_TYPE_FRAME_RANGE)
    param(solver, "sourceFrameRange").set(1, 1)
    param(solver, "cycleLength").setValue(10 * LAST_FRAME)

    to_usd = make("GeoToUSD", 0, 500)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")
    visualize = make("VolumeVisualize", 200, 500)
    require(visualize.connectInput(0, solver), "connect the PyroSolver into the VolumeVisualize")
    param(visualize, "guidesOnly").setValue(True)
    param(visualize, "group").setValue(GUIDE)
    param(visualize, "mode").setValue(MODE_PLANE)
    param(visualize, "planeAxis").setValue(AXIS_Z)
    param(visualize, "planeOffset").setValue(0.5)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 600)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        # The viewport can be rebuilt while the graph evaluates, so it is looked up on every read.
        try:
            v = view()
            return v.property(name) if v is not None else None
        except RuntimeError:
            return None

    def scene_error():
        return prop("natronSceneError")

    def scene_drawn():
        return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not scene_error()

    def synced_at_ms():
        return prop("natronSceneSyncedAtMs") or 0

    def now_ms():
        return int(time.time() * 1000)

    def shown(frame, asked_ms):
        return app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn()

    def show(frame, asked_ms=None):
        # Seeking to the frame the timeline already holds redraws nothing, so a caller in that
        # case passes the time of the change that does make the view sync.
        asked_ms = now_ms() if asked_ms is None else asked_ms
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        check(ok, "the scene view shows frame %d (%r)" % (frame, scene_error()))

    def framed():
        value = prop("natronSceneFramedBounds")
        if not value or len(value) != 6:
            return None
        return [float(x) for x in value]

    def framed_bounds(frame):
        view().setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(view(), "frameScene")
        ok = yield ("until", lambda: framed() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view publishes the bounds of the smoke at frame %d (%r)" % (frame, scene_error()))
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        b = framed()
        report("NOTE frame %d bounds min (%.3f, %.3f, %.3f) max (%.3f, %.3f, %.3f)" % tuple([frame] + b))
        return b

    def geo_bounds():
        try:
            v = view()
            if v is None:
                return None
            v.setProperty("natronGeoPublishBounds", True)
            b = v.property("natronGeoBounds")
        except RuntimeError:
            return None
        if not b or len(b) != 6:
            return None
        return [float(x) for x in b]

    def flat_slice(b):
        if b is None:
            return False
        e = [b[i + 3] - b[i] for i in range(3)]
        return e[2] < FLAT and e[0] > MIN_EXTENT and e[1] > MIN_EXTENT

    def solve_to(frame, asked_ms=None):
        yield from show(1, asked_ms)
        first = yield from framed_bounds(1)
        for f in range(2, frame + 1):
            yield from show(f)
        last = yield from framed_bounds(frame)
        return first, last

    def knob_checks():
        section("knobs")
        for node in fresh:
            knob = param(node, STENCIL_KNOB)
            check(knob.getLabel() == STENCIL_LABEL,
                  "%s labels %s %r (got %r)" % (node.getPluginID(), STENCIL_KNOB, STENCIL_LABEL, knob.getLabel()))
            check(knob.getValue() == "", "%s's %s is empty by default (got %r)"
                  % (node.getPluginID(), STENCIL_KNOB, knob.getValue()))
            knob.setValue("mask")
            check(knob.getValue() == "mask", "%s's %s takes a field name" % (node.getPluginID(), STENCIL_KNOB))
            knob.setValue("")
        toggle = param(solver, VISUALIZE_KNOB)
        check(toggle.getLabel() == VISUALIZE_LABEL,
              "PyroSolver labels %s %r (got %r)" % (VISUALIZE_KNOB, VISUALIZE_LABEL, toggle.getLabel()))
        check(not toggle.getValue(), "%s is off by default" % VISUALIZE_KNOB)
        toggle.setValue(True)
        check(toggle.getValue(), "%s turns on" % VISUALIZE_KNOB)
        toggle.setValue(False)
        check(not toggle.getValue(), "%s turns off again" % VISUALIZE_KNOB)

    def steps():
        knob_checks()

        section("setup")
        param(solver, "hourglassAmount").setValue(FILTER_AMOUNT)
        param(solver, "hourglassScaleByDivergence").setValue(False)
        param(solver, VISUALIZE_KNOB).setValue(True)
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("solve without a stencil")
        started = time.monotonic()
        first, free = yield from solve_to(LAST_FRAME, connected_ms)
        report("NOTE frames 1 to %d solved in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        check(free[4] > first[4] + MIN_SHIFT,
              "buoyancy lifts the top of the smoke from y = %.3f at frame 1 to y = %.3f at frame %d"
              % (first[4], free[4], LAST_FRAME))

        section("filter strength slice")
        # connectInput refuses an input that is already connected.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, visualize), "connect the Viewer to the VolumeVisualize")
        ok = yield ("until", lambda: flat_slice(geo_bounds()) and not scene_error(), POLL_TIMEOUT_S)
        report("NOTE slice bounds %r, error %r" % (geo_bounds(), scene_error()))
        check(ok, "the VolumeVisualize draws a %s slice as wide as the smoke and flat along Z" % GUIDE)
        yield ("sleep", SETTLE_MS)
        message = visualize.getPersistentMessage() or ""
        check(message == "", "the VolumeVisualize finds the %s guide and leaves no warning (got %r)" % (GUIDE, message))
        shot("m1075_pyro_filter_strength_plane.png")

        section("solve with a closed stencil")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, to_usd), "connect the Viewer back to the GeoToUSD")
        param(buoyancy, STENCIL_KNOB).setValue("density")
        start, stencilled = yield from solve_to(LAST_FRAME)
        check(stencilled[4] <= start[4] + 0.5 * MIN_SHIFT,
              "a stencil closed everywhere keeps the top of the smoke at y = %.3f, not y = %.3f, by frame %d"
              % (start[4], stencilled[4], LAST_FRAME))
        check(stencilled[4] + MIN_SHIFT < free[4],
              "the stencil changes the solve: top at y = %.3f with it against y = %.3f without"
              % (stencilled[4], free[4]))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
