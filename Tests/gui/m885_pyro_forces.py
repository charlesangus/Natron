"""A PyroBuoyancy and a PyroWind chained on a PyroSolver's Forces input lift the smoke and carry it along +x.

A Bound Range above the smoke leaves it out of the wind, so it drifts less; a PyroFieldForce with Treat As
Wind and a constant force volume carries it along +x with the wind off. On a fresh PyroWind the control
field and bound toggles enable their knobs, and the field force's Join Speed shows only with Treat As Wind.

Solved on the CPU: it is deterministic and needs no device. The bounds compared are the world
bounds of the stage the 3D view draws, published as natronSceneFramedBounds once the view frames it.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

# Below the CI per-script timeout, so the traceback lands before the outer kill.
WATCHDOG_S = 780
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 24
# The bound and Treat As Wind solves stop here to keep the run short.
MID_FRAME = 8
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
WIND_SPEED = 1.0
# Fast enough that the wind's drift by MID_FRAME is more than a voxel.
WIND_RATE = 8.0
# The y range the smoke never reaches, so the bound weighs it 0.
BOUND_ABOVE_SMOKE = (5.0, 6.0)
FORCE_RADIUS = 3.0
FORCE_VOXEL_SIZE = 0.2
# A surface scatter would leave the force volume a shell at FORCE_RADIUS, empty around the smoke.
VOLUME_SCATTER = 2
FORCE_VOLUMES_INPUT = 1
# The smoke bounds the view publishes grow a tile (0.8) at a time, and the field force leaves the
# air outside the tiles still, so the target must carry the front well over a unit by MID_FRAME.
TARGET_SPEED = 10.0
# A voxel: less than that could be the rounding of the bounds to the voxel lattice.
MIN_SHIFT = VOXEL_SIZE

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
    wind = make("PyroWind", 200, 200)
    require(wind.connectInput(0, buoyancy), "connect the PyroBuoyancy into the PyroWind")
    param(wind, "windSpeed").setValue(WIND_SPEED)
    param(wind, "windDirection").set(1.0, 0.0, 0.0)
    param(wind, "turnSpeed").setValue(WIND_RATE)
    param(wind, "joinSpeed").setValue(WIND_RATE)

    force_sphere = make("GeoPrimitive", 400, 0)
    param(force_sphere, "type").setValue(SHAPE_SPHERE)
    param(force_sphere, "sphereRadius").setValue(FORCE_RADIUS)
    force_source = make("PyroSource", 400, 100)
    require(force_source.connectInput(0, force_sphere), "connect the force GeoPrimitive into its PyroSource")
    param(force_source, "mode").setValue(VOLUME_SCATTER)
    param(force_source, "particleSeparation").setValue(FORCE_VOXEL_SIZE)
    force_raster = make("VolumeRasterizeAttributes", 400, 200)
    require(force_raster.connectInput(0, force_source), "connect the force PyroSource into its VolumeRasterizeAttributes")
    param(force_raster, "attributes").setValue("density")
    param(force_raster, "voxelSize").setValue(FORCE_VOXEL_SIZE)
    push = make("VolumeWrangle", 400, 300)
    require(push.connectInput(0, force_raster), "connect the force VolumeRasterizeAttributes into the VolumeWrangle")
    param(push, "createMissingGrids").setValue(True)
    param(push, "snippet").setValue("v@push = set(1, 0, 0);")
    field_force = make("PyroFieldForce", 200, 300)
    require(field_force.connectInput(0, wind), "connect the PyroWind into the PyroFieldForce")
    param(field_force, "volumes").setValue("push")
    # At Scale 0 without Treat As Wind and with no Force Volumes input the field force does
    # nothing, and the force volume chain stays out of the solves before its own check.
    param(field_force, "scale").setValue(0.0)

    fresh_wind = make("PyroWind", 600, 200)

    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, field_force), "connect the PyroFieldForce into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    to_usd = make("GeoToUSD", 0, 400)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 500)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_error():
        v = view()
        return v.property("natronSceneError") if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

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

    def drawn_bounds():
        v = view()
        value = v.property("natronSceneFramedBounds") if v is not None else None
        if not value or len(value) != 6:
            return None
        return [float(x) for x in value]

    def framed_bounds(frame):
        view().setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(view(), "frameScene")
        ok = yield ("until", lambda: drawn_bounds() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view publishes the bounds of the smoke at frame %d (%r)" % (frame, scene_error()))
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        b = drawn_bounds()
        report("NOTE frame %d bounds min (%.3f, %.3f, %.3f) max (%.3f, %.3f, %.3f)" % tuple([frame] + b))
        return b

    def centre_x(b):
        return 0.5 * (b[0] + b[3])

    def solve_to(frame):
        started = time.monotonic()
        yield from show(1)
        for f in range(2, frame + 1):
            yield from show(f)
        report("NOTE frames 1 to %d solved in %.2f s" % (frame, time.monotonic() - started))
        b = yield from framed_bounds(frame)
        return b

    def check_toggle(node, toggle, names):
        for name in names:
            check(not param(node, name).getIsEnabled(), "%s is disabled while %s is off" % (name, toggle))
        param(node, toggle).setValue(True)
        for name in names:
            check(param(node, name).getIsEnabled(), "%s is enabled once %s is on" % (name, toggle))

    def steps():
        section("knobs")
        check_toggle(fresh_wind, "useControlField", ["controlField", "controlRange"])
        check_toggle(fresh_wind, "useBoundControl", ["boundDirection", "boundRange", "boundControlRamp"])
        join_speed = param(field_force, "joinSpeed")
        check(not join_speed.getIsVisible(), "Join Speed is hidden while Treat As Wind is off")
        param(field_force, "treatAsWind").setValue(True)
        check(join_speed.getIsVisible(), "Join Speed shows once Treat As Wind is on")
        param(field_force, "treatAsWind").setValue(False)
        check(not join_speed.getIsVisible(), "Join Speed hides again with Treat As Wind off")

        section("setup")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("frame 1")
        yield from show(1, connected_ms)
        first = yield from framed_bounds(1)

        section("solve")
        started = time.monotonic()
        mid = None
        for frame in range(2, LAST_FRAME + 1):
            yield from show(frame)
            if frame == MID_FRAME:
                mid = yield from framed_bounds(MID_FRAME)
        report("NOTE frames 2 to %d solved in %.2f s" % (LAST_FRAME, time.monotonic() - started))

        section("frame %d" % LAST_FRAME)
        last = yield from framed_bounds(LAST_FRAME)
        check(last[4] > first[4] + MIN_SHIFT,
              "buoyancy lifts the top of the smoke from y = %.3f at frame 1 to y = %.3f at frame %d"
              % (first[4], last[4], LAST_FRAME))
        first_x = 0.5 * (first[0] + first[3])
        last_x = 0.5 * (last[0] + last[3])
        check(last_x > first_x + MIN_SHIFT,
              "the wind carries the smoke along +x, its centre from x = %.3f to x = %.3f" % (first_x, last_x))
        yield ("sleep", SETTLE_MS)
        shot("m885_pyro_forces_f24.png")

        section("bound control")
        free_drift = centre_x(mid) - first_x
        param(wind, "useBoundControl").setValue(True)
        param(wind, "boundRange").set(BOUND_ABOVE_SMOKE[0], BOUND_ABOVE_SMOKE[1])
        bounded = yield from solve_to(MID_FRAME)
        bounded_drift = centre_x(bounded) - first_x
        check(bounded_drift + 0.5 * MIN_SHIFT < free_drift,
              "a Bound Range above the smoke cuts its +x drift by frame %d from %.3f to %.3f"
              % (MID_FRAME, free_drift, bounded_drift))
        param(wind, "useBoundControl").setValue(False)

        section("treat as wind")
        param(wind, "windSpeed").setValue(0.0)
        require(field_force.connectInput(FORCE_VOLUMES_INPUT, push), "connect the VolumeWrangle into the PyroFieldForce Force Volumes")
        param(field_force, "treatAsWind").setValue(True)
        param(field_force, "scale").setValue(TARGET_SPEED)
        param(field_force, "joinSpeed").setValue(WIND_RATE)
        carried = yield from solve_to(MID_FRAME)
        carried_drift = centre_x(carried) - first_x
        check(carried_drift > MIN_SHIFT,
              "Treat As Wind with a constant +x volume carries the smoke centre from x = %.3f to x = %.3f by frame %d"
              % (first_x, centre_x(carried), MID_FRAME))
        param(field_force, "treatAsWind").setValue(False)
        accelerated = yield from solve_to(MID_FRAME)
        check(centre_x(carried) > centre_x(accelerated) + MIN_SHIFT,
              "the volume as a target velocity carries the smoke further than as an acceleration: x = %.3f against %.3f"
              % (centre_x(carried), centre_x(accelerated)))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
