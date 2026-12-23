"""A fire cooled by PyroDissipate: a PyroSource (flame and temperature) rasterised into a PyroSolver that burns it, with a
PyroBuoyancy and a PyroDissipate chained on its Forces input.

Solved on the CPU for LAST_FRAME frames. A VolumeWrangle after the solver keeps the temperature only where there is no
flame, above the source, so the largest value of that temperature is the heat the smoke carried away from the fire. A
PyroPostProcess with Compute Min/Max Values stores each volume's largest value in its metadata as pyroMax, a VDBWrite
renders frame LAST_FRAME to a .vdb file, and the script reads pyroMax for each grid from that file.

Checks at frame LAST_FRAME: the solve holds flame; it holds density although the source emits none, so combustion made
it; and the smoke above the flame is warm but cooler than the source temperature. The same frames are then solved again
with the PyroDissipate temperature row's rate at 0, and the smoke above the flame must be clearly warmer there, so the
cooling is the PyroDissipate's and not advection's. Saves m886_pyro_fire_f36.png.
"""
import os
import re
import struct
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 900
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 300.0
SETTLE_MS = 700
LAST_FRAME = 36
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
# PyroSource's Attribute menu: Custom, then the common attributes in order.
ATTRIBUTE_TEMPERATURE = 2
ATTRIBUTE_FLAME = 3
SOURCE_TEMPERATURE = 1.0
# Above the source's top, with room for the rasterised points' radius.
ABOVE_SOURCE_Y = SPHERE_RADIUS + 3 * VOXEL_SIZE
FLAME_CUT = 1e-3
FRAME_RANGE_MANUAL = 2
COMPRESSION_NONE = 0
# The temperature row of a fresh PyroDissipate, and how much cooler than without it the smoke must be.
TEMPERATURE_RATE_PARAM = "dissipate2Rate"
COOLED_SHARE = 0.9

try:
    import faulthandler

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    folder = os.path.join(OUT, "m886-pyro-fire")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))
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
    param(source, "attributes").setValue(2)
    param(source, "attribute1Attribute").setValue(ATTRIBUTE_FLAME)
    param(source, "attribute1DefaultValue").setValue(1.0)
    param(source, "attribute2Attribute").setValue(ATTRIBUTE_TEMPERATURE)
    param(source, "attribute2DefaultValue").setValue(SOURCE_TEMPERATURE)
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("flame temperature")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)

    buoyancy = make("PyroBuoyancy", 200, 100)
    dissipate = make("PyroDissipate", 200, 200)
    require(dissipate.connectInput(0, buoyancy), "connect the PyroBuoyancy into the PyroDissipate")

    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, dissipate), "connect the PyroDissipate into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    param(solver, "source1SourceVolume").setValue("flame")
    param(solver, "source1TargetField").setValue("flame")
    param(solver, "source2SourceVolume").setValue("temperature")
    param(solver, "source2TargetField").setValue("temperature")
    param(solver, "createFlameField").setValue(True)
    param(solver, "emitDensityFromFlame").setValue(True)
    param(solver, "fieldsToExport").setValue(3)
    param(solver, "exportField3Field").setValue("flame")
    export_flame = solver.getParam("exportField3Export")
    if export_flame is not None:
        export_flame.setValue(True)

    above = make("VolumeWrangle", 0, 400)
    require(above.connectInput(0, solver), "connect the PyroSolver into the VolumeWrangle")
    param(above, "snippet").setValue("if (@flame > %g || @P.y < %g) { @temperature = 0; }" % (FLAME_CUT, ABOVE_SOURCE_Y))
    post = make("PyroPostProcess", 0, 500)
    require(post.connectInput(0, above), "connect the VolumeWrangle into the PyroPostProcess")
    param(post, "computeMinMaxValues").setValue(True)
    write = make("VDBWrite", 200, 600)
    require(write.connectInput(0, post), "connect the PyroPostProcess into the VDBWrite")
    param(write, "compression").setValue(COMPRESSION_NONE)
    param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)
    param(write, "firstFrame").setValue(LAST_FRAME)
    param(write, "lastFrame").setValue(LAST_FRAME)
    to_usd = make("GeoToUSD", 0, 600)
    require(to_usd.connectInput(0, post), "connect the PyroPostProcess into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 700)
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

    # An OpenVDB grid descriptor starts with the grid's name and its tree type, each a length-prefixed string; the
    # grid's metadata follows it, each entry its name, its type name, a byte count and the value.
    DESCRIPTOR = re.compile(rb"([\x01-\x7f])\x00\x00\x00([A-Za-z_][A-Za-z0-9_.]*)[\x01-\x7f]\x00\x00\x00Tree_")
    PYRO_MAX = struct.pack("<I", 7) + b"pyroMax" + struct.pack("<I", 6) + b"double" + struct.pack("<I", 8)

    def maxima_in(path):
        """{grid name: pyroMax} for the grids of the .vdb file at path."""
        with open(path, "rb") as f:
            data = f.read()
        grids = [(m.start(), m.group(2).decode()) for m in DESCRIPTOR.finditer(data) if ord(m.group(1)) == len(m.group(2))]
        found = {}
        at = data.find(PYRO_MAX)
        while at >= 0:
            owners = [name for start, name in grids if start < at]
            value_at = at + len(PYRO_MAX)
            if owners and value_at + 8 <= len(data):
                found[owners[-1]] = struct.unpack("<d", data[value_at:value_at + 8])[0]
            at = data.find(PYRO_MAX, at + 1)
        return found

    def write_maxima(label):
        """Renders frame LAST_FRAME through the VDBWrite and returns {grid name: largest value}."""
        path = os.path.join(folder, "%s.%04d.vdb" % (label, LAST_FRAME))
        param(write, "filename").setValue(os.path.join(folder, label + ".####.vdb"))
        app.render(write, LAST_FRAME, LAST_FRAME)
        state = {"maxima": {}}

        def written():
            if not os.path.exists(path) or os.path.getsize(path) == 0:
                return False
            state["maxima"] = maxima_in(path)
            return bool(state["maxima"])

        ok = yield ("until", written, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, directory %r" % (write.getPersistentMessage(), sorted(os.listdir(folder))))
        require(ok, "the VDBWrite writes %s with pyroMax metadata" % os.path.basename(path))
        for name in sorted(state["maxima"]):
            report("NOTE %s %s is at most %.4f" % (label, name, state["maxima"][name]))
        return state["maxima"]

    def solve_all():
        for frame in range(2, LAST_FRAME + 1):
            yield from show(frame)

    def steps():
        section("setup")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("solve")
        started = time.monotonic()
        yield from show(1, connected_ms)
        yield from solve_all()
        report("NOTE frames 1 to %d solved in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        yield ("sleep", SETTLE_MS)
        shot("m886_pyro_fire_f36.png")

        section("fields at frame %d" % LAST_FRAME)
        cooled = yield from write_maxima("cooled")
        flame = cooled.get("flame")
        require(flame is not None, "the solve exports a flame volume")
        check(flame > 0.0, "the solve holds flame (largest %.4f)" % flame)
        density = cooled.get("density")
        require(density is not None, "the solve exports a density volume")
        check(density > 0.0, "combustion makes density from the flame, the source emitting none (largest %.4f)" % density)
        warm = cooled.get("temperature")
        require(warm is not None, "the solve exports a temperature volume")
        check(warm > 0.0, "the smoke carries heat above the flame (largest %.4f)" % warm)
        check(warm < SOURCE_TEMPERATURE,
              "the smoke above the flame has cooled below the source temperature %.2f (largest %.4f)"
              % (SOURCE_TEMPERATURE, warm))

        section("the same solve without cooling")
        yield from show(1)
        rate = param(dissipate, TEMPERATURE_RATE_PARAM)
        check(rate.getValue() > 0.0, "the PyroDissipate cools temperature by default (rate %.4f)" % rate.getValue())
        uncooled_ms = now_ms()
        rate.setValue(0.0)
        yield from show(1, uncooled_ms)
        yield from solve_all()
        uncooled = (yield from write_maxima("uncooled")).get("temperature")
        require(uncooled is not None, "the uncooled solve exports a temperature volume")
        check(warm < COOLED_SHARE * uncooled,
              "the PyroDissipate cools the smoke above the flame: largest %.4f against %.4f with its temperature rate at 0"
              % (warm, uncooled))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
