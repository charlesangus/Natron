"""A PyroSolver's checkpoint writes and resumes show in its knobs, its note and the timeline.

Solved on the CPU: it is deterministic and needs no device. Nothing is connected to the PyroMerge
on the solver's Forces input, so the chain runs no microsolver; bypassing the PyroMerge still makes
another simulation, which is how the frames solved in memory are dropped while the checkpoints on
disk stay. The viewer is parked on frame 1 meanwhile: a bypassed solve up to the written frame
would write its own checkpoints over the ones the resume is meant to find.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m894_pyro_checkpoints.py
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
WRITTEN_FRAME = 20
ASKED_FRAME = 22
INTERVAL = 5
TRAIL_LENGTH = 2
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
TOAST_TIMEOUT_MS = 600000

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QLabel, QLineEdit, QScrollArea

    import guitest as gt
    import notification_common as nc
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

    checkpoint_folder = os.path.join(OUT, "checkpoints")
    os.makedirs(checkpoint_folder, exist_ok=True)
    for name in os.listdir(checkpoint_folder):
        if name.endswith(".ngeo"):
            os.remove(os.path.join(checkpoint_folder, name))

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
    param(solver, "checkpointFolder").setValue(checkpoint_folder)
    param(solver, "checkpointInterval").setValue(INTERVAL)
    param(solver, "checkpointTrailLength").setValue(TRAIL_LENGTH)
    param(solver, "saveCheckpoints").setValue(True)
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
    status = param(solver, "checkpointStatus")
    show_button = param(solver, "showCheckpoints")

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

    def resume_frames():
        return frames_property("natronResumeFrames")

    def note():
        return solver.getPersistentMessage() or ""

    def status_text():
        return status.getValue() or ""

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

    def line_at_most(frame):
        got = cached_frames()
        return all(f <= frame for f in got)

    def listing_texts():
        """The checkpoint listings on the solver's notification cards, oldest first."""
        title = solver.getLabel()
        texts = [c["notificationMessage"] or "" for c in nc.cards() if c["notificationTitle"] == title]
        return [t for t in texts if "Checkpoints in " in t]

    def listing():
        """The newest checkpoint listing Show Checkpoints posted, or empty while none is up."""
        texts = listing_texts()
        return texts[-1] if texts else ""

    def close_listings():
        title = solver.getLabel()
        for _ in range(10):
            if not nc.press_in_card(title, "notificationToastClose"):
                break
            yield ("sleep", 100)
        ok = yield ("until", lambda: not listing_texts(), POLL_TIMEOUT_S)
        check(ok, "the listing cards close (%r)" % (nc.titles(),))

    def node_graph():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def status_label(panel):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and "on disk" in w.text():
                    return w
            except RuntimeError:
                continue
        return None

    def solver_panel():
        label = solver.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def status_shown():
        panel = solver_panel()
        return panel is not None and status_label(panel) is not None

    def grab_status_panel(name):
        gt.close_all_panels()
        app.selectNode(solver, True)
        graph = node_graph()
        require(graph is not None, "the node graph is on screen")
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: solver_panel() is not None, POLL_TIMEOUT_S)
        check(ok, "the solver's settings panel opens")
        if not ok:
            return
        param(solver, "checkpoints").setOpened(True)
        ok = yield ("until", status_shown, POLL_TIMEOUT_S)
        check(ok, "the solver's panel shows the Checkpoints group with Checkpoint Status")
        if not ok:
            return
        panel = solver_panel()
        label = status_label(panel)
        for area in panel.findChildren(QScrollArea):
            if area.isAncestorOf(label):
                area.ensureWidgetVisible(label, 50, 200)
        yield ("sleep", SETTLE_MS)
        panel = solver_panel()
        label = status_label(panel) if panel is not None else None
        check(label is not None and ("frame %d" % WRITTEN_FRAME) in label.text(),
              "the panel's Checkpoint Status line names frame %d (%r)" % (WRITTEN_FRAME, label.text() if label else None))
        path = os.path.join(OUT, name)
        if panel is not None and panel.grab().save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save " + path)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

    def grab_timeline(name):
        w = timeline()
        if w is None:
            report("NOTE no timeline to grab for " + name)
            return
        grabbed = w.grabFramebuffer() if hasattr(w, "grabFramebuffer") else w.grab()
        path = os.path.join(OUT, name)
        if grabbed.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save " + path)

    def written_name(frame):
        return "pyro.v1.%04d.ngeo" % frame

    def steps():
        section("setup")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None and timeline() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view and the timeline are up")
        require(nc.main_window() is not None, "the main window has its notification button")
        nc.set_timeouts(TOAST_TIMEOUT_MS, TOAST_TIMEOUT_MS)
        yield from show(1, connected_ms)
        ok = yield ("until", lambda: "none on disk" in status_text(), POLL_TIMEOUT_S)
        check(ok, "Checkpoint Status starts with none on disk (%r)" % status_text())

        section("write")
        yield from show(WRITTEN_FRAME)
        ok = yield ("until", lambda: ("frame %d" % WRITTEN_FRAME) in status_text(), POLL_TIMEOUT_S)
        check(ok, "Checkpoint Status names frame %d (%r)" % (WRITTEN_FRAME, status_text()))
        text = status_text()
        check(text.startswith("Last written: frame %d " % WRITTEN_FRAME) and written_name(WRITTEN_FRAME) in text,
              "Checkpoint Status names the file written last (%r)" % text)
        check(text.endswith("%d on disk (frames %d, %d)" % (TRAIL_LENGTH, WRITTEN_FRAME - INTERVAL, WRITTEN_FRAME)),
              "Checkpoint Status counts the trail kept on disk (%r)" % text)
        on_disk = sorted(n for n in os.listdir(checkpoint_folder) if n.endswith(".ngeo"))
        check(on_disk == [written_name(WRITTEN_FRAME - INTERVAL), written_name(WRITTEN_FRAME)],
              "the folder holds the trail (%r)" % (on_disk,))
        yield from grab_status_panel("m894_pyro_checkpoints_status.png")

        section("listing")
        show_button.trigger()
        ok = yield ("until", lambda: bool(listing()), POLL_TIMEOUT_S)
        check(ok, "Show Checkpoints posts a listing notification (cards %r)" % (nc.titles(),))
        text = listing()
        for frame in (WRITTEN_FRAME - INTERVAL, WRITTEN_FRAME):
            check(("frame %d, " % frame) in text, "the listing has frame %d (%r)" % (frame, text))
        check(text.count(", matching: ") == TRAIL_LENGTH, "both files match the simulation (%r)" % text)
        check("Checkpoints in " not in note(), "the listing stays off the node's message (%r)" % note())
        report("NOTE listing: %r" % text)
        yield ("sleep", SETTLE_MS)
        shot("m894_pyro_checkpoints_listing.png")

        section("stale")
        # Frame 1 is before the first checkpoint is due, so no solve here reads or writes one. The
        # scene at frame 1 comes out the same either way, so the view skips the refresh; no wait for it.
        yield from show(1)
        bypass.setValue(True)
        ok = yield ("until", lambda: line_at_most(1), POLL_TIMEOUT_S)
        check(ok, "bypassing the PyroMerge drops the frames solved in memory (%r)" % cached_frames())
        yield ("sleep", SETTLE_MS)
        show_button.trigger()
        ok = yield ("until", lambda: ", stale: " in listing(), POLL_TIMEOUT_S)
        text = listing()
        check(ok and text.count(", stale: ") == TRAIL_LENGTH and ", matching: " not in text,
              "with the PyroMerge bypassed every file is listed stale (%r)" % (listing_texts(),))
        yield from close_listings()
        bypass.setValue(False)
        ok = yield ("until", lambda: line_at_most(1), POLL_TIMEOUT_S)
        check(ok, "lifting the bypass brings back none of the frames solved before it (%r)" % cached_frames())
        yield ("sleep", SETTLE_MS)

        section("resume")
        yield from show(ASKED_FRAME)
        expected = "Resumed from checkpoint frame %d (" % WRITTEN_FRAME
        ok = yield ("until", lambda: expected in note(), POLL_TIMEOUT_S)
        message = note()
        check(ok, "the note says the solve resumed from frame %d (%r)" % (WRITTEN_FRAME, message))
        check((written_name(WRITTEN_FRAME) + "); solving %d…%d" % (WRITTEN_FRAME + 1, ASKED_FRAME)) in message,
              "the note names the file and the frames solved (%r)" % message)
        report("NOTE resume note: %r" % message)
        ok = yield ("until", lambda: WRITTEN_FRAME in resume_frames(), POLL_TIMEOUT_S)
        check(ok, "the timeline marks frame %d as the resume frame (%r)" % (WRITTEN_FRAME, resume_frames()))
        got = cached_frames()
        check(all(f in got for f in range(WRITTEN_FRAME, ASKED_FRAME + 1)) and all(f >= WRITTEN_FRAME for f in got if f > 1),
              "the cache line holds frames %d to %d and nothing solved before the resume (%r)" % (WRITTEN_FRAME, ASKED_FRAME, got))
        yield ("sleep", SETTLE_MS)
        shot("m894_pyro_checkpoints_resume.png")
        grab_timeline("m894_pyro_checkpoints_timeline.png")
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
