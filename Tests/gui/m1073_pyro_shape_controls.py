"""The controls of PyroDisturb, PyroTurbulence and PyroShred: their labels, defaults and enabled states, and a solve
that changes when PyroDisturb's Rotational Force is toggled.

Graph: GeoPrimitive sphere -> PyroSource -> VolumeRasterizeAttributes (density temperature) -> PyroSolver, with
PyroBuoyancy -> PyroDisturb on Forces, then the solver into a VDBConvert meshing the density at ISOVALUE, shown in
Viewer1. Solved on the CPU: it is deterministic and needs no device. A PyroTurbulence and a PyroShred stand beside the
graph for the control checks. The bounds compared are those of the geometry the 3D view draws (natronGeoBounds).

Checks:
  - every control checked has the readable form of its script name as its label and its documented default;
  - the controls a node does not have are absent (Turbulence has Grain, not Roughness; Shred draws no noise);
  - Disturb's Block Size is enabled only in Block-Based mode and Scale only in Continuous mode;
  - Shred's Temp Influence Rate is enabled only while Modify Temperature is not Off;
  - the density isosurface at frame LAST_FRAME moves when Rotational Force is turned on.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m1073_pyro_shape_controls.py
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 720
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
LAST_FRAME = 10
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
DISTURB_AMOUNT = 30.0
CONVERT_TO_POLYGONS = 0
ISOVALUE = 0.1
MODE_CONTINUOUS = 0
MODE_BLOCK_BASED = 1
SHIFT_OFF = 0
SHIFT_GRADIENT_ONLY = 1
SHIFT_TEMPERATURE = 2
TOLERANCE = 1e-9

DISTURB_DEFAULTS = [
    ("amount", 0.0), ("rotationalForce", False), ("mode", MODE_CONTINUOUS), ("scale", 1.0), ("blockSize", 0.25),
    ("roughness", 0.5), ("pulseLength", 1.0), ("maxOctaves", 3), ("lacunarity", 2.0), ("seed", 0),
    ("thresholdField", "density"), ("useControlField", False), ("controlField", "density"),
    ("remapControlField", False), ("exportGuideField", False),
]
TURBULENCE_DEFAULTS = [
    ("amount", 0.0), ("scale", 0.4), ("grain", 0.5), ("attenuation", 1.0), ("pulseLength", 1.0),
    ("maxOctaves", 3), ("seed", 1), ("thresholdField", "density"), ("useAsRange", False),
    ("useControlField", False), ("controlField", "density"), ("remapControlField", False),
    ("exportGuideField", False),
]
SHRED_DEFAULTS = [
    ("amount", 0.0), ("temperatureField", "temperature"), ("temperatureThreshold", 0.2), ("thresholdWidth", 0.1),
    ("squash", 1.0), ("stretch", 1.0), ("clipGradient", 1.0), ("modifyTemperature", SHIFT_OFF),
    ("tempInfluenceRate", 0.1), ("useControlField", False), ("controlField", "density"),
    ("remapControlField", False), ("exportGuideField", False),
]
ABSENT = {
    "PyroDisturb": ["grain", "attenuation", "useAsRange", "temperatureField", "squash", "modifyTemperature"],
    "PyroTurbulence": ["roughness", "rotationalForce", "mode", "blockSize", "lacunarity", "temperatureField"],
    "PyroShred": ["seed", "mode", "scale", "blockSize", "roughness", "pulseLength", "maxOctaves", "lacunarity",
                  "thresholdField", "thresholdRange", "rotationalForce", "grain", "attenuation"],
}
TWO_D_DEFAULTS = {
    "PyroDisturb": [("thresholdRange", (0.05, 0.0)), ("controlRange", (0.0, 1.0))],
    "PyroTurbulence": [("thresholdRange", (0.0, 1.0)), ("controlRange", (0.0, 1.0))],
    "PyroShred": [("controlRange", (0.0, 1.0))],
}

try:
    import faulthandler

    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, viewer_up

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

    def readable(name):
        words = re.sub(r"([a-z0-9])([A-Z])", r"\1 \2", name).split(" ")
        return " ".join(w[:1].upper() + w[1:] for w in words)

    def same(a, b):
        if isinstance(b, bool) or isinstance(b, str):
            return a == b
        return abs(float(a) - float(b)) <= TOLERANCE

    def check_controls(node, plugin, defaults):
        for name, default in defaults:
            p = node.getParam(name)
            check(p is not None, "%s has %s" % (plugin, name))
            if p is None:
                continue
            check(p.getLabel() == readable(name),
                  "%s %s is labelled %r (got %r)" % (plugin, name, readable(name), p.getLabel()))
            value = p.getValue()
            check(same(value, default), "%s %s defaults to %r (got %r)" % (plugin, name, default, value))
        for name, default in TWO_D_DEFAULTS[plugin]:
            p = node.getParam(name)
            check(p is not None, "%s has %s" % (plugin, name))
            if p is None:
                continue
            check(p.getLabel() == readable(name),
                  "%s %s is labelled %r (got %r)" % (plugin, name, readable(name), p.getLabel()))
            value = (p.getValue(0), p.getValue(1))
            check(same(value[0], default[0]) and same(value[1], default[1]),
                  "%s %s defaults to %r (got %r)" % (plugin, name, default, value))
        for name in ABSENT[plugin]:
            check(node.getParam(name) is None, "%s has no %s" % (plugin, name))

    def enabled(node, name):
        return bool(param(node, name).getIsEnabled())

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
    turbulence = make("PyroTurbulence", 400, 100)
    shred = make("PyroShred", 400, 200)
    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(FORCES_INPUT, disturb), "connect the PyroDisturb into the PyroSolver Forces input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    iso = make("VDBConvert", 0, 400)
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

    def solid(b):
        return b is not None and all(b[i + 3] - b[i] > 0.0 for i in range(3))

    def settle(label, ready):
        ok = yield ("until", lambda: ready(bounds()) and not prop("natronSceneError"), POLL_TIMEOUT_S)
        report("NOTE %s: bounds %r, error %r" % (label, prop("natronGeoBounds"), prop("natronSceneError")))
        return ok

    def steps():
        section("labels and defaults")
        check_controls(disturb, "PyroDisturb", DISTURB_DEFAULTS)
        check_controls(turbulence, "PyroTurbulence", TURBULENCE_DEFAULTS)
        check_controls(shred, "PyroShred", SHRED_DEFAULTS)

        section("enabled states")
        mode = param(disturb, "mode")
        check(enabled(disturb, "scale") and not enabled(disturb, "blockSize"),
              "PyroDisturb in Continuous mode enables Scale and disables Block Size")
        mode.setValue(MODE_BLOCK_BASED)
        yield ("sleep", 200)
        check(enabled(disturb, "blockSize") and not enabled(disturb, "scale"),
              "PyroDisturb in Block-Based mode enables Block Size and disables Scale")
        mode.setValue(MODE_CONTINUOUS)
        shift = param(shred, "modifyTemperature")
        check(not enabled(shred, "tempInfluenceRate"), "PyroShred disables Temp Influence Rate while Modify Temperature is Off")
        for value, label in ((SHIFT_GRADIENT_ONLY, "Shift Gradient Only"), (SHIFT_TEMPERATURE, "Shift Temperature")):
            shift.setValue(value)
            yield ("sleep", 200)
            check(enabled(shred, "tempInfluenceRate"), "PyroShred enables Temp Influence Rate with %s" % label)
        shift.setValue(SHIFT_OFF)
        yield ("sleep", 200)
        check(not enabled(shred, "tempInfluenceRate"), "PyroShred disables Temp Influence Rate again with Off")

        section("viewer")
        require(viewer.connectInput(0, iso), "connect the Viewer to the VDBConvert")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view is up")

        section("rotational force")
        param(disturb, "amount").setValue(DISTURB_AMOUNT)
        py_viewer.seek(LAST_FRAME)
        ok = yield from settle("the pushed density isosurface", lambda b: solid(b) and prop("natronGeoFrame") == LAST_FRAME)
        require(ok, "VDBConvert meshes the density at %g at frame %d" % (ISOVALUE, LAST_FRAME))
        pushed = bounds()
        param(disturb, "rotationalForce").setValue(True)
        py_viewer.seek(LAST_FRAME)
        ok = yield from settle("Rotational Force on",
                               lambda b: solid(b) and prop("natronGeoFrame") == LAST_FRAME and b != pushed)
        rotated = bounds()
        check(ok, "the density isosurface with Rotational Force on (%r) differs from the one with it off (%r)"
              % (rotated, pushed))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
