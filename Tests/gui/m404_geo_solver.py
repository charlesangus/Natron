"""A geometry solver in the GUI: GeoPrimitive -> GeoKernel (velocity) -> GeoSolverBegin -> GeoKernel
(@P += @v * @TimeInc) -> GeoSolverEnd -> GeoToUSD -> Viewer1.

Graph: a GeoPrimitive cube whose points get v = (0, SPEED, 0) units per second, then a solver whose
body moves each point by its velocity over one step. At frame f the cube has risen
SPEED * (f - 1) / fps. The stage is read by flattening the GeoToUSD to a .usda through a probe
USDWrite and opening it with pxr.

Sections:
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the scene view with
    no error; frames 1, 24 and 48 are flattened and hold the cube risen as far as the frame says;
  - scrub: back to frame 10, the stage holds the cube at frame 10's height;
  - edit: the body's snippet changes to move by twice the velocity; frame 10 then holds the cube
    risen twice as far, so the simulation started over;
  - seek: with SEEK_SUBSTEPS substeps and frames 1 to SEEK_KEPT_FRAME solved, the timeline jumps
    to JUMP_FRAME and, with no edit, back to SEEK_KEPT_FRAME after LONG_COOK_MS. The kept frame
    must show within SEEK_TIMEOUT_S, while the jump would still be solving, and the longest
    heartbeat gap must stay under MAX_GAP_MS;
  - cancel: with a heartbeat running (a 5 ms Qt timer on the main thread, recording the wall-clock
    gap between ticks), the timeline jumps to JUMP_FRAME with SLOW_SUBSTEPS substeps, then back to
    frame 10 after LONG_COOK_MS. The scene view must show frame 10 within CANCEL_TIMEOUT_S, and the
    longest heartbeat gap must stay under MAX_GAP_MS;
  - cut: a second body GeoKernel moving by the velocity again goes between the body and the
    GeoSolverEnd; with CUT_SUBSTEPS substeps the timeline goes to CUT_FRAME and, while that solves,
    the second body node is cut through the node graph's Edit > Cut. The GeoSolverEnd must then
    solve again: the scene view syncs after the cut within RESOLVE_TIMEOUT_S with no edit made, the
    GeoSolverEnd shows no error, and CUT_FRAME holds the cube risen as the body without the cut
    node moves it.
Screenshots: m404_geo_solver_f1.png, m404_geo_solver_f24.png, m404_geo_solver_f48.png,
m404_geo_solver_seek.png and m404_geo_solver_cancelled.png in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m404_geo_solver.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
CANCEL_TIMEOUT_S = float(os.environ.get("NATRON_TEST_CANCEL_TIMEOUT_S", "10"))
MAX_GAP_MS = float(os.environ.get("NATRON_TEST_MAX_GAP_MS", "100"))
LONG_COOK_MS = 3000
LAST_FRAME = 48
SCRUB_FRAME = 10
JUMP_FRAME = 500
SLOW_SUBSTEPS = 20000
SEEK_SUBSTEPS = int(os.environ.get("NATRON_TEST_SEEK_SUBSTEPS", "2000"))
SEEK_KEPT_FRAME = 3
SEEK_TIMEOUT_S = float(os.environ.get("NATRON_TEST_SEEK_TIMEOUT_S", "1"))
SPEED = 2.0
TOLERANCE = 1e-3
SHOT_FRAMES = (1, 24, 48)
CUT_FRAME = 40
CUT_SUBSTEPS = int(os.environ.get("NATRON_TEST_CUT_SUBSTEPS", "400"))
CUT_AFTER_MS = 1000
RESOLVE_TIMEOUT_S = float(os.environ.get("NATRON_TEST_RESOLVE_TIMEOUT_S", "120"))
# GeoPrimitive's Type, GeoKernel's Run Over, GeoSolverBegin's Method.
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
METHOD_PREV_FRAME = 0
BODY = "@P += @v * @TimeInc;"
BODY_EDITED = "@P += 2 * @v * @TimeInc;"

try:
    from PySide6.QtCore import Q_ARG, QMetaObject, QObject, Qt, QTimer
    from PySide6.QtWidgets import QApplication, QTabBar
    from pxr import Usd, UsdGeom

    from guitest import OUT, check, class_name, finish, node_error, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    app.getProjectParam("frameRange").set(1, JUMP_FRAME)
    fps = float(app.getProjectParam("frameRate").getValue())
    require(fps > 0.0, "the project has a frame rate (%r)" % fps)

    cube = make("GeoPrimitive", 0, 0)
    param(cube, "type").setValue(SHAPE_CUBE)
    velocity = make("GeoKernel", 0, 100)
    require(velocity.connectInput(0, cube), "connect the GeoPrimitive into the velocity GeoKernel")
    param(velocity, "runOver").setValue(RUN_OVER_POINTS)
    param(velocity, "snippet").setValue("v@v = {0, %r, 0};" % SPEED)
    begin = make("GeoSolverBegin", 0, 200)
    require(begin.connectInput(0, velocity), "connect the velocity GeoKernel into the GeoSolverBegin")
    param(begin, "method").setValue(METHOD_PREV_FRAME)
    body = make("GeoKernel", 0, 300)
    require(body.connectInput(0, begin), "connect the GeoSolverBegin into the body GeoKernel")
    param(body, "runOver").setValue(RUN_OVER_POINTS)
    param(body, "snippet").setValue(BODY)
    end = make("GeoSolverEnd", 0, 400)
    require(end.connectInput(0, body), "connect the body GeoKernel into the GeoSolverEnd")
    to_usd = make("GeoToUSD", 0, 500)
    require(to_usd.connectInput(0, end), "connect the GeoSolverEnd into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 600)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 300, 500)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")
    counter = [0]

    found_view = [None]

    def view():
        # Scanning every widget costs the main thread tens of milliseconds on the CI runner, inside
        # the heartbeat window the seek and cancel phases time, so a view still shown is kept.
        v = found_view[0]
        if v is not None:
            try:
                if v.isVisible():
                    return v
            except RuntimeError:
                pass
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        found_view[0] = views[0] if views else None
        return found_view[0]

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

    def sync_requests():
        v = view()
        return v.property("natronSceneSyncRequests") if v is not None else None

    def now_ms():
        return int(time.time() * 1000)

    def read_stage(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "solver%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def mean_y(stage, frame):
        """The mean y over every Mesh point of the stage at frame, or None for none."""
        total = 0.0
        count = 0
        for prim in stage.Traverse():
            mesh = UsdGeom.Mesh(prim)
            if not mesh:
                continue
            for p in mesh.GetPointsAttr().Get(Usd.TimeCode(frame)) or []:
                total += p[1]
                count += 1
        return (total / count) if count else None

    rest = [None]

    def risen(frame, factor=1.0):
        """Checks that the stage at frame holds the cube risen SPEED * factor * (frame - 1) / fps."""
        stage = read_stage(frame)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % frame)
        y = mean_y(stage, frame)
        require(y is not None, "the stage at frame %d holds the cube" % frame)
        if rest[0] is None:
            rest[0] = y if frame == 1 else None
        require(rest[0] is not None, "the cube's height at frame 1 is known")
        expected = SPEED * factor * (frame - 1) / fps
        check(abs((y - rest[0]) - expected) < TOLERANCE,
              "frame %d: the cube has risen %.4f (%.4f)" % (frame, expected, y - rest[0]))

    gaps = {"last": None, "max_ms": 0.0, "ticks": 0, "max_at": None}
    heartbeat = QTimer()
    heartbeat.setInterval(5)

    def tick():
        now = time.monotonic()
        if gaps["last"] is not None:
            gap_ms = (now - gaps["last"]) * 1000.0
            if gap_ms > gaps["max_ms"]:
                gaps["max_ms"] = gap_ms
                gaps["max_at"] = now
        gaps["last"] = now
        gaps["ticks"] += 1

    heartbeat.timeout.connect(tick)

    toggle = [0]

    def native_heartbeat():
        """Natron's main-thread heartbeat, there when NATRON_MAIN_HEARTBEAT=1."""
        instance = QApplication.instance()
        return instance.findChild(QObject, "natronMainHeartbeat", Qt.FindDirectChildrenOnly) if instance is not None else None

    def native_gaps(label, reset=False):
        """Reports the native heartbeat's longest gap and its gaps over 100 ms; reset clears them first."""
        hb = native_heartbeat()
        if hb is None:
            report("NOTE %s: no native main-thread heartbeat" % label)
            return
        # Qt reports a property change only when the value differs.
        toggle[0] += 1
        hb.setProperty("natronMainGapSample", toggle[0])
        if reset:
            toggle[0] += 1
            hb.setProperty("natronMainGapReset", toggle[0])
        over = hb.property("natronMainGapsOver100") or []
        report("NOTE %s: monotonic %.3f, native longest main-thread gap %.1f ms, %d gap(s) over 100 ms %r"
               % (label, time.monotonic(), float(hb.property("natronMainGapMaxMs") or 0.0), len(over), list(over)))

    def scene_wait_max_ms():
        v = view()
        value = v.property("natronSceneMainWaitMaxMs") if v is not None else None
        return float(value) if value is not None else 0.0

    def report_section_end(label, wait_before):
        native_gaps("%s end" % label)
        report("NOTE %s: scene view main-thread wait max went from %.1f to %.1f ms"
               % (label, wait_before, scene_wait_max_ms()))

    def show(frame, since_ms=None):
        """Moves the timeline to frame and waits for the scene view to show it, synced no earlier than since_ms."""
        asked_ms = now_ms() if since_ms is None else since_ms
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn(),
                    POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def show_node_graph():
        """Brings the node graph to the front of its pane. Returns (graph, pane, previous tab index) or None."""
        graphs = list(widgets_of("NodeGraph"))
        for graph in graphs:
            pane = graph.parentWidget()
            while pane is not None and class_name(pane) != "TabWidget":
                pane = pane.parentWidget()
            bars = pane.findChildren(QTabBar) if pane is not None else []
            if not bars:
                if graph.isVisible():
                    return graph, None, -1
                continue
            previous = bars[0].currentIndex()
            if graph.isVisible():
                return graph, pane, previous
            for i in range(bars[0].count()):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph, pane, previous
            QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, previous))
        return None

    def steps():
        section("playback")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        risen(1)
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
            if frame in SHOT_FRAMES:
                yield ("sleep", SETTLE_MS)
                shot("m404_geo_solver_f%d.png" % frame)
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        for frame in SHOT_FRAMES:
            risen(frame)

        section("scrub")
        yield from show(SCRUB_FRAME)
        risen(SCRUB_FRAME)

        section("edit")
        edit_ms = now_ms()
        param(body, "snippet").setValue(BODY_EDITED)
        yield from show(SCRUB_FRAME, edit_ms)
        risen(SCRUB_FRAME, 2.0)
        risen(LAST_FRAME, 2.0)

        section("seek")
        param(end, "substeps").setValue(SEEK_SUBSTEPS)
        for frame in range(1, SEEK_KEPT_FRAME + 1):
            yield from show(frame)
        gaps["last"] = None
        gaps["max_ms"] = 0.0
        gaps["ticks"] = 0
        gaps["max_at"] = None
        wait_before = scene_wait_max_ms()
        native_gaps("seek start", reset=True)
        report("NOTE seek: heartbeat start at monotonic %.3f" % time.monotonic())
        heartbeat.start()
        jump_ms = now_ms()
        report("NOTE seek: jump to frame %d at monotonic %.3f" % (JUMP_FRAME, time.monotonic()))
        py_viewer.seek(JUMP_FRAME)
        yield ("sleep", LONG_COOK_MS)
        check(synced_at_ms() < jump_ms,
              "the jump to frame %d is still solving after %d ms (no scene synced since)" % (JUMP_FRAME, LONG_COOK_MS))
        report("NOTE %r scene syncs requested before seeking back to frame %d" % (sync_requests(), SEEK_KEPT_FRAME))
        started = time.monotonic()
        back_ms = now_ms()
        report("NOTE seek: seek back to frame %d at monotonic %.3f" % (SEEK_KEPT_FRAME, started))
        py_viewer.seek(SEEK_KEPT_FRAME)
        ok = yield ("until", lambda: app.timelineGetTime() == SEEK_KEPT_FRAME and synced_at_ms() >= back_ms and scene_drawn(),
                    SEEK_TIMEOUT_S)
        took = time.monotonic() - started
        heartbeat.stop()
        report("NOTE seek: awaited sync seen at monotonic %.3f; the longest heartbeat gap ended at monotonic %s"
               % (time.monotonic(), "%.3f" % gaps["max_at"] if gaps["max_at"] is not None else "never"))
        report_section_end("seek", wait_before)
        report("NOTE %r scene syncs requested when the wait for frame %d ended" % (sync_requests(), SEEK_KEPT_FRAME))
        report("NOTE kept frame %d shown %.2f s after seeking back from the jump; longest heartbeat gap %.1f ms over %d ticks"
               % (SEEK_KEPT_FRAME, took, gaps["max_ms"], gaps["ticks"]))
        check(ok, "the kept frame %d shows within %g s of seeking back from the jump" % (SEEK_KEPT_FRAME, SEEK_TIMEOUT_S))
        check(gaps["max_ms"] < MAX_GAP_MS,
              "the GUI thread never stalls for %g ms or more (%.1f ms)" % (MAX_GAP_MS, gaps["max_ms"]))
        yield ("sleep", SETTLE_MS)
        shot("m404_geo_solver_seek.png")
        risen(SEEK_KEPT_FRAME, 2.0)

        section("cancel")
        gaps["last"] = None
        gaps["max_ms"] = 0.0
        gaps["ticks"] = 0
        gaps["max_at"] = None
        wait_before = scene_wait_max_ms()
        native_gaps("cancel start", reset=True)
        report("NOTE cancel: heartbeat start at monotonic %.3f" % time.monotonic())
        heartbeat.start()
        # The timeline is at the jump before the edit, so the edit's own refresh is the jump and no
        # shorter solve (the kept frame's) can finish and sync inside the wait.
        report("NOTE cancel: jump to frame %d at monotonic %.3f" % (JUMP_FRAME, time.monotonic()))
        py_viewer.seek(JUMP_FRAME)
        param(end, "substeps").setValue(SLOW_SUBSTEPS)
        long_edit_ms = now_ms()
        yield ("sleep", LONG_COOK_MS)
        # scene_drawn() stays true on the previous scene while a new one cooks, so it cannot show a cook running.
        check(synced_at_ms() < long_edit_ms,
              "the jump to frame %d is still solving after %d ms (no scene synced since)" % (JUMP_FRAME, LONG_COOK_MS))
        started = time.monotonic()
        back_ms = now_ms()
        report("NOTE cancel: seek to frame %d at monotonic %.3f" % (SCRUB_FRAME, started))
        param(end, "substeps").setValue(1)
        py_viewer.seek(SCRUB_FRAME)
        ok = yield ("until", lambda: app.timelineGetTime() == SCRUB_FRAME and synced_at_ms() >= back_ms and scene_drawn(),
                    CANCEL_TIMEOUT_S)
        took = time.monotonic() - started
        heartbeat.stop()
        report("NOTE cancel: awaited sync seen at monotonic %.3f; the longest heartbeat gap ended at monotonic %s"
               % (time.monotonic(), "%.3f" % gaps["max_at"] if gaps["max_at"] is not None else "never"))
        report_section_end("cancel", wait_before)
        report("NOTE frame %d shown %.2f s after leaving the jump; longest heartbeat gap %.1f ms over %d ticks"
               % (SCRUB_FRAME, took, gaps["max_ms"], gaps["ticks"]))
        check(ok, "the jump is cancelled and frame %d shown within %g s" % (SCRUB_FRAME, CANCEL_TIMEOUT_S))
        check(gaps["max_ms"] < MAX_GAP_MS,
              "the GUI thread never stalls for %g ms or more (%.1f ms)" % (MAX_GAP_MS, gaps["max_ms"]))
        yield ("sleep", SETTLE_MS)
        shot("m404_geo_solver_cancelled.png")
        risen(SCRUB_FRAME, 2.0)

        section("cut")
        extra = make("GeoKernel", 200, 350)
        param(extra, "runOver").setValue(RUN_OVER_POINTS)
        param(extra, "snippet").setValue(BODY)
        require(extra.connectInput(0, body), "connect the body GeoKernel into the second body GeoKernel")
        end.disconnectInput(0)
        require(end.connectInput(0, extra), "connect the second body GeoKernel into the GeoSolverEnd")
        risen(SCRUB_FRAME, 3.0)
        param(end, "substeps").setValue(CUT_SUBSTEPS)
        solve_ms = now_ms()
        py_viewer.seek(CUT_FRAME)
        yield ("sleep", CUT_AFTER_MS)
        check(synced_at_ms() < solve_ms,
              "frame %d is still solving after %d ms (no scene synced since)" % (CUT_FRAME, CUT_AFTER_MS))
        front = show_node_graph()
        require(front is not None, "the node graph is up")
        graph, pane, previous_tab = front
        app.clearSelection()
        app.selectNode(extra, True)
        cut_ms = now_ms()
        started = time.monotonic()
        # The slot Edit > Cut in the node graph's menu triggers: a shortcut would need the window active.
        QMetaObject.invokeMethod(graph, "cutSelectedNodes")
        # The scene view only counts while visible, so the tab that was in front goes back before the wait.
        if pane is not None:
            QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, previous_tab))
        yield ("sleep", 0)
        source = end.getInput(0)
        require(source is not None and source.getScriptName() == body.getScriptName(),
                "the cut reconnects the GeoSolverEnd to the body GeoKernel (%r)"
                % (source.getScriptName() if source is not None else None))
        ok = yield ("until", lambda: synced_at_ms() >= cut_ms and scene_drawn(), RESOLVE_TIMEOUT_S)
        report("NOTE frame %d synced %.2f s after the cut (%s); the GeoSolverEnd shows %r"
               % (CUT_FRAME, time.monotonic() - started, "solved again" if ok else "no sync", node_error(end)))
        check(ok, "the GeoSolverEnd solves frame %d again after the cut, within %g s" % (CUT_FRAME, RESOLVE_TIMEOUT_S))
        check(node_error(end) == "", "the GeoSolverEnd shows no error after solving again (%r)" % node_error(end))
        param(end, "substeps").setValue(1)
        risen(CUT_FRAME, 2.0)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
