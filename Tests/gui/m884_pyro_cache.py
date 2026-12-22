"""The timeline's cache line and the info widget read a PyroSolver's kept frames.

Solved on the CPU: it is deterministic and needs no device. Nothing is connected to the PyroMerge
on the solver's Forces input, so the chain runs no microsolver and the solver's note that nothing
moves the smoke is expected.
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
SHAPE_SPHERE = 3
SCRUB_FRAMES = (5, 17, 3, 24, 12)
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
    source = make("PyroSource", 0, 100)
    require(source.connectInput(0, sphere), "connect the GeoPrimitive into the PyroSource")
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("density temperature")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)
    forces = make("PyroMerge", 200, 200)
    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    require(solver.connectInput(2, forces), "connect the PyroMerge into the PyroSolver Forces input")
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
    bypass = param(forces, "disableNode")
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

    def show(frame, asked_ms=None):
        # Seeking to the frame the timeline already holds redraws nothing, so a caller in that
        # case passes the time of the change that does make the view sync.
        asked_ms = now_ms() if asked_ms is None else asked_ms
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def play(first_asked_ms=None):
        # Returns the frames shown without the kept-frame label, which a frame solved to be shown
        # does not have.
        started = time.monotonic()
        solved = []
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame, first_asked_ms if frame == 1 else None)
            if not kept_label_shown():
                solved.append(frame)
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        return solved

    def line_covers_all():
        return all(f in cached_frames() for f in range(1, LAST_FRAME + 1))

    def line_at_most(frame):
        got = cached_frames()
        return LAST_FRAME not in got and all(f <= frame for f in got)

    def steps():
        section("setup")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None and timeline() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view and the timeline are up")

        section("playback")
        solved = yield from play(connected_ms)
        check(solved, "the first playback solves frames, shown without the kept-frame label (%r)" % (solved,))
        ok = yield ("until", line_covers_all, POLL_TIMEOUT_S)
        check(ok, "the cache line holds frames 1 to %d (%r)" % (LAST_FRAME, cached_frames()))
        ram = ram_frames()
        check(all(f in ram for f in range(1, LAST_FRAME + 1)),
              "frames 1 to %d are all in the RAM set (%r)" % (LAST_FRAME, ram))
        yield ("sleep", SETTLE_MS)
        shot("m884_pyro_cache_f24.png")

        section("kept frame")
        yield from show(KEPT_FRAME)
        ok = yield ("until", kept_label_shown, POLL_TIMEOUT_S)
        check(ok, "the info widget flags frame %d as a kept simulation frame" % KEPT_FRAME)
        check(KEPT_FRAME in cached_frames(), "frame %d stays on the cache line" % KEPT_FRAME)

        section("scrub")
        for frame in SCRUB_FRAMES:
            yield from show(frame)
            check(kept_label_shown(), "scrubbing to frame %d shows the kept frame rather than solving it again" % frame)
            check(line_covers_all(), "scrubbing to frame %d leaves frames 1 to %d cached (%r)" % (frame, LAST_FRAME, cached_frames()))

        section("bypass")
        yield from show(KEPT_FRAME)
        bypass.setValue(True)
        ok = yield ("until", lambda: line_at_most(KEPT_FRAME), POLL_TIMEOUT_S)
        check(ok, "bypassing the PyroMerge clears the cache line to at most frame %d (%r)" % (KEPT_FRAME, cached_frames()))

        section("reset")
        yield from play()
        ok = yield ("until", line_covers_all, POLL_TIMEOUT_S)
        check(ok, "after the bypass, playing again fills the cache line to frame %d (%r)" % (LAST_FRAME, cached_frames()))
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
