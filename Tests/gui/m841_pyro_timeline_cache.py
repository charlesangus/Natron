"""The timeline's cache line and the info widget read a PyroSolver's kept frames.

Graph: the one of m542_pyro_smoke.py (GeoPrimitive sphere -> VDBFromPolygons -> PyroSolver -> GeoToUSD ->
Viewer1), solved on the CPU, project range 1 to LAST_FRAME.

Sections:
  - playback: frames 1 to LAST_FRAME are shown one after the other; the timeline's cache line then holds
    every one of them, all in the RAM set;
  - kept frame: showing frame KEPT_FRAME again sets the info widget's kept-simulation-frame label;
  - edit: a new Buoyancy Scale clears the line to at most the frame shown;
  - reset: after playing again, Reset Simulation with an earlier frame shown clears the line to at most that frame.
Screenshot: m841_pyro_timeline_cache_f24.png in $NATRON_GUI_TEST_OUT, with the line full.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m841_pyro_timeline_cache.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 540
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 24
KEPT_FRAME = 10
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
EDITED_BUOYANCY = 0.5
SHAPE_SPHERE = 3
USE_GPU_OFF = 2

try:
    from PySide6.QtWidgets import QApplication

    import faulthandler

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
    fog = make("VDBFromPolygons", 0, 100)
    require(fog.connectInput(0, sphere), "connect the GeoPrimitive into the VDBFromPolygons")
    param(fog, "fogVDB").setValue(True)
    param(fog, "distanceVDB").setValue(False)
    param(fog, "fogName").setValue("density")
    param(fog, "voxelSize").setValue(VOXEL_SIZE)
    solver = make("PyroSolver", 0, 200)
    require(solver.connectInput(0, fog), "connect the VDBFromPolygons into the PyroSolver")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "sourceVolume2").setValue("density")
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    to_usd = make("GeoToUSD", 0, 300)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")
    buoyancy = param(solver, "buoyancyScale")
    reset_button = param(solver, "resetSimulation")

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

    def timeline():
        visible = [w for w in widgets_of("TimeLineGui") if w.isVisible()]
        return hold(visible[0]) if visible else None

    def frames_property(name):
        w = timeline()
        value = w.property(name) if w is not None else None
        return sorted(int(t) for t in value) if value is not None else []

    def cached_frames():
        return frames_property("natronCachedFrames")

    def ram_frames():
        return frames_property("natronCachedFramesInRAM")

    def kept_label_shown():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "keptSimulationFrame" and w.isVisible():
                    return True
            except RuntimeError:
                continue
        return False

    def shown(frame, asked_ms):
        return app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn()

    def show(frame):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def play():
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))

    def line_covers_all():
        return all(f in cached_frames() for f in range(1, LAST_FRAME + 1))

    def line_at_most(frame):
        got = cached_frames()
        return LAST_FRAME not in got and all(f <= frame for f in got)

    def steps():
        section("setup")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None and timeline() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view and the timeline are up")

        section("playback")
        yield from show(1)
        yield from play()
        ok = yield ("until", line_covers_all, POLL_TIMEOUT_S)
        check(ok, "the cache line holds frames 1 to %d (%r)" % (LAST_FRAME, cached_frames()))
        ram = ram_frames()
        check(all(f in ram for f in range(1, LAST_FRAME + 1)),
              "frames 1 to %d are all in the RAM set (%r)" % (LAST_FRAME, ram))
        yield ("sleep", SETTLE_MS)
        shot("m841_pyro_timeline_cache_f24.png")

        section("kept frame")
        yield from show(KEPT_FRAME)
        ok = yield ("until", kept_label_shown, POLL_TIMEOUT_S)
        check(ok, "the info widget flags frame %d as a kept simulation frame" % KEPT_FRAME)
        check(KEPT_FRAME in cached_frames(), "frame %d stays on the cache line" % KEPT_FRAME)

        section("edit")
        buoyancy.setValue(EDITED_BUOYANCY)
        ok = yield ("until", lambda: line_at_most(KEPT_FRAME), POLL_TIMEOUT_S)
        check(ok, "a new Buoyancy Scale clears the cache line to at most frame %d (%r)" % (KEPT_FRAME, cached_frames()))

        section("reset")
        yield from show(1)
        yield from play()
        ok = yield ("until", line_covers_all, POLL_TIMEOUT_S)
        check(ok, "after the edit, playing again fills the cache line to frame %d (%r)" % (LAST_FRAME, cached_frames()))
        yield from show(KEPT_FRAME)
        reset_button.trigger()
        ok = yield ("until", lambda: line_at_most(KEPT_FRAME), POLL_TIMEOUT_S)
        check(ok, "Reset Simulation clears the cache line to at most frame %d (%r)" % (KEPT_FRAME, cached_frames()))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
