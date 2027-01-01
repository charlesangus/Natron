"""A pause leaves every viewer on the frame the timeline was on when it was paused: in the 3D view at a
loop wrap and at a bounce turn, and in the 2D viewer at a loop wrap.

The build must publish the natronPausedFrame, natronPausedFrameShown and natronDisplayedFrame viewer
properties; without them the script stops at the first check that needs one.

Each 3D round invalidates the frames (a knob edit), shows the last frame, and plays from it, so the
frame the timeline moves to next is still being evaluated when the pause lands. A sampling timer pauses the
viewer the moment the timeline is seen to leave the last frame for a lower one.

Checks, per pass:
  - right after the pause the view still shows the last frame while the timeline shows the next one,
    in at least one round, so the scenario is reached;
  - once playback has stopped (the viewer's natronPausedFrameShown counter moves), the timeline is
    still on the frame it was paused on and the view shows that frame;
  - neither moves afterwards, so playback did not resume.
And, with the viewer idle and on the timeline's frame, a pause and a seek to that frame ask no render.

Run through Tests/gui/run-gui-test.sh. Results go to $NATRON_GUI_TEST_OUT. Exit status 0 only if every
check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
WRAP_TIMEOUT_S = 60.0
STEADY_MS = 500
IDLE_MS = 500
SAMPLE_MS = 2
FIRST = 1
FRAMES = int(os.environ.get("PAUSE_WRAP_FRAMES", "6"))
LAST = FIRST + FRAMES - 1
ROUNDS = int(os.environ.get("PAUSE_WRAP_ROUNDS", "5"))
COUNT = int(os.environ.get("PAUSE_WRAP_POINTS", "200000"))

try:
    import NatronEngine
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, viewer_up, widgets_of

    LOOP = NatronEngine.Natron.PlaybackModeEnum.ePlaybackModeLoop
    BOUNCE = NatronEngine.Natron.PlaybackModeEnum.ePlaybackModeBounce

    try:
        app.getProjectParam("frameRange").set(FIRST, LAST)
    except Exception:
        report("NOTE could not set the project frame range: " + traceback.format_exc().splitlines()[-1])

    card = app.createNode("GeoPrimitive")
    require(card is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    scatter.getParam("totalCount").setValue(COUNT)
    scatter.getParam("relaxPoints").setValue(False)
    kernel = app.createNode("GeoKernel")
    require(kernel is not None, "create GeoKernel", plugin_problem("GeoKernel"))
    require(scatter.connectInput(0, card), "connect the GeoScatter to the card")
    require(kernel.connectInput(0, scatter), "connect the GeoKernel to the GeoScatter")
    checker = app.createNode("CheckerBoard")
    require(checker is not None, "create CheckerBoard", plugin_problem("CheckerBoard"))

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((card, scatter, kernel, viewer)):
        node.setPosition(0, 100 * i)
    checker.setPosition(200, 200)
    py_viewer = {}
    keep = {}

    def scene_view():
        # findChild searches in C++: walking every widget from Python would hold the main thread
        # longer than a played frame.
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def geo_frame():
        v = scene_view()
        value = v.property("natronGeoFrame") if v is not None else None
        return None if value is None else int(round(float(value)))

    def image_frame():
        for w in widgets_of("ViewerGL"):
            if w.isVisible():
                value = w.property("natronDisplayedFrame")
                return None if value is None else int(value)
        return None

    def counter(name):
        total = 0
        for w in widgets_of("ViewerGL"):
            value = w.property(name)
            if value is not None:
                total += int(value)
        return total

    def clear_paused_frame():
        for w in widgets_of("ViewerGL"):
            w.setProperty("natronPausedFrame", None)

    def paused_frame():
        for w in widgets_of("ViewerGL"):
            value = w.property("natronPausedFrame")
            if value is not None:
                return int(value)
        return None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def pv():
        if "v" not in py_viewer:
            py_viewer["v"] = app.getViewer(viewer.getScriptName())
        return py_viewer["v"]

    def watch_and_pause(state, shown):
        # Pausing from the sampling timer, the moment the timeline leaves the last frame, is as close to
        # "right after the wrap" as a script gets: the frame past it is still being rendered.
        state["last"] = None
        state["paused"] = False

        def sample():
            if state["paused"]:
                return
            frame = app.timelineGetTime()
            last = state["last"]
            state["last"] = frame
            if last is not None and frame < last:
                state["paused"] = True
                state["sampled"] = frame
                state["renders"] = counter("natronPauseFrameRenders")
                state["stopped"] = counter("natronPausedFrameShown")
                clear_paused_frame()
                pv().pause()
                # The frame the pause took: the scheduler thread may have moved the timeline past the
                # sampled frame by the time the pause ran.
                state["paused_at"] = paused_frame()
                state["shown_after_pause"] = shown()
                state["timeline_after_pause"] = app.timelineGetTime()

        timer = QTimer()
        timer.setInterval(SAMPLE_MS)
        timer.timeout.connect(sample)
        timer.start()
        keep["timer"] = timer

    def stop_watching():
        timer = keep.pop("timer", None)
        if timer is not None:
            timer.stop()

    def invalidate_3d(n):
        kernel.getParam("snippet").setValue("@P.y += %.4f * sin(@Frame * 0.3 + @P.x * 4.0);" % (0.25 + 0.001 * n))

    def pause_pass(name, mode, shown, invalidate):
        section(name)
        pv().setPlaybackMode(mode)
        reached = 0
        for n in range(ROUNDS):
            invalidate(n)
            pv().seek(LAST)
            ok = yield ("until", lambda: shown() == LAST and app.timelineGetTime() == LAST, POLL_TIMEOUT_S)
            require(ok, "round %d: on frame %d before playing (view %r, timeline %d)" % (n, LAST, shown(), app.timelineGetTime()))
            state = {}
            watch_and_pause(state, shown)
            pv().startForward()
            ok = yield ("until", lambda: state["paused"], WRAP_TIMEOUT_S)
            stop_watching()
            check(ok, "round %d: playback left frame %d and was paused" % (n, LAST))
            if not ok:
                pv().pause()
                continue
            frame = state["paused_at"]
            require(frame is not None, "round %d: the pause recorded the timeline's frame (natronPausedFrame is not published; "
                    "this build lacks the pause instrumentation)" % n)
            stale = state["shown_after_pause"] != frame
            reached += 1 if stale else 0
            report("NOTE round %d: paused on frame %d (sampled %d), view %r right after the pause"
                   % (n, frame, state["sampled"], state["shown_after_pause"]))
            ok = yield ("until", lambda: counter("natronPausedFrameShown") > state["stopped"], POLL_TIMEOUT_S)
            check(ok, "round %d: the viewer resynchronised once playback had stopped" % n)
            ok = yield ("until", lambda: shown() == frame and app.timelineGetTime() == frame, POLL_TIMEOUT_S)
            check(ok, "round %d: after the pause the timeline and the view are on the paused frame %d (view %r, timeline %d)"
                  % (n, frame, shown(), app.timelineGetTime()))
            report("NOTE round %d: %d render(s) asked by the resynchronisation" % (n, counter("natronPauseFrameRenders") - state["renders"]))
            yield ("sleep", STEADY_MS)
            check(shown() == frame and app.timelineGetTime() == frame,
                  "round %d: playback stayed stopped on frame %d (view %r, timeline %d)" % (n, frame, shown(), app.timelineGetTime()))
        check(reached > 0, "the pause landed while the next frame was rendering in %d of %d rounds" % (reached, ROUNDS))

    def no_extra_render(name, shown):
        section(name)
        frame = app.timelineGetTime()
        ok = yield ("until", lambda: shown() == frame, POLL_TIMEOUT_S)
        require(ok, "the view shows the timeline's frame %d (%r)" % (frame, shown()))
        before = counter("natronPauseFrameRenders")
        pv().pause()
        yield ("sleep", IDLE_MS)
        check(counter("natronPauseFrameRenders") == before, "a pause with the view on the timeline's frame asks no render")
        pv().seek(frame)
        yield ("sleep", IDLE_MS)
        check(counter("natronPauseFrameRenders") == before, "a seek to the frame the view shows asks no render")

    def steps():
        require(viewer.connectInput(0, kernel), "connect the Viewer to the GeoKernel")
        ok = yield ("until", lambda: viewer_up() or scene_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        pv().seek(FIRST)
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the 3D view shows the geometry (%r)" % (scene_view().property("natronSceneError") if scene_view() else None,))

        yield from pause_pass("3d-loop", LOOP, geo_frame, invalidate_3d)
        yield from pause_pass("3d-bounce", BOUNCE, geo_frame, lambda n: invalidate_3d(ROUNDS + n))
        yield from no_extra_render("3d-idle", geo_frame)

        viewer.disconnectInput(0)
        require(viewer.connectInput(0, checker), "connect the Viewer to the CheckerBoard")
        ok = yield ("until", lambda: image_frame() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the 2D viewer shows an image")
        # A 2D frame renders too fast to be caught in flight; the pause lands between the timeline's move
        # and the next frame's display instead, which leaves the view just as far behind.
        yield from pause_pass("2d-loop", LOOP, image_frame, lambda n: None)
        yield from no_extra_render("2d-idle", image_frame)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
