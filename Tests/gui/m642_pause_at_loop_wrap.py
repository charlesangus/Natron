"""Pausing playback right after the loop wraps leaves the 3D view on the timeline's frame.

Graph: GeoPrimitive (card) -> GeoScatter -> GeoWrangle moving @P with @Frame -> Viewer1, over frames
1-PAUSE_FRAMES with the viewer looping. Playback starts at the first frame, and the moment the timeline
is seen to jump back from the last frame to an earlier one the viewer is paused, PAUSES times.

Checks, per pause:
  - the timeline wrapped before the pause (it moved to a lower frame);
  - the 3D view comes to show the frame the timeline is on (natronGeoFrame == the timeline frame),
    waiting on that condition rather than for a fixed time;
  - a manual seek to the frame the timeline is already on leaves the view on that frame.

Run through Tests/gui/run-gui-test.sh. Results go to $NATRON_GUI_TEST_OUT. Exit status 0 only if every
check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
WRAP_TIMEOUT_S = 60.0
SETTLE_MS = 300
SAMPLE_MS = 2
FIRST = 1
FRAMES = int(os.environ.get("PAUSE_WRAP_FRAMES", "8"))
LAST = FIRST + FRAMES - 1
PAUSES = int(os.environ.get("PAUSE_WRAP_PAUSES", "10"))
COUNT = 1000

try:
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, viewer_up

    try:
        app.getProjectParam("frameRange").set(FIRST, LAST)
    except Exception:
        report("NOTE could not set the project frame range: " + traceback.format_exc().splitlines()[-1])

    card = app.createNode("GeoPrimitive")
    require(card is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    scatter.getParam("count").setValue(COUNT)
    wrangle = app.createNode("GeoWrangle")
    require(wrangle is not None, "create GeoWrangle", plugin_problem("GeoWrangle"))
    wrangle.getParam("snippet").setValue("@P.y += 0.25 * sin(@Frame * 0.3 + @P.x * 4.0);")
    require(scatter.connectInput(0, card), "connect the GeoScatter to the card")
    require(wrangle.connectInput(0, scatter), "connect the GeoWrangle to the GeoScatter")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((card, scatter, wrangle, viewer)):
        node.setPosition(0, 100 * i)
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

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def pv():
        if "v" not in py_viewer:
            py_viewer["v"] = app.getViewer(viewer.getScriptName())
        return py_viewer["v"]

    def watch_for_wrap_and_pause(state):
        # Pausing from the sampling timer, the moment the wrap is seen, is as close to "right after
        # the wrap" as a script gets: the frame past the wrap is still being evaluated.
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
                state["wrapped_to"] = frame
                pv().pause()

        timer = QTimer()
        timer.setInterval(SAMPLE_MS)
        timer.timeout.connect(sample)
        timer.start()
        keep["timer"] = timer

    def stop_watching():
        timer = keep.pop("timer", None)
        if timer is not None:
            timer.stop()

    def steps():
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the GeoWrangle")
        ok = yield ("until", lambda: viewer_up() or scene_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        pv().seek(FIRST)
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the 3D view shows the geometry (%r)" % (scene_view().property("natronSceneError") if scene_view() else None,))
        ok = yield ("until", lambda: geo_frame() == FIRST, POLL_TIMEOUT_S)
        require(ok, "the 3D view starts on frame %d (%r)" % (FIRST, geo_frame()))

        for n in range(PAUSES):
            pv().seek(FIRST)
            ok = yield ("until", lambda: geo_frame() == FIRST and app.timelineGetTime() == FIRST, POLL_TIMEOUT_S)
            require(ok, "pause %d: back on frame %d before playing (%r, %d)" % (n, FIRST, geo_frame(), app.timelineGetTime()))
            state = {}
            watch_for_wrap_and_pause(state)
            pv().startForward()
            ok = yield ("until", lambda: state["paused"], WRAP_TIMEOUT_S)
            stop_watching()
            check(ok, "pause %d: playback wrapped and was paused" % n)
            if not ok:
                pv().pause()
                continue
            yield ("sleep", SETTLE_MS)
            timeline = app.timelineGetTime()
            ok = yield ("until", lambda: geo_frame() == app.timelineGetTime(), POLL_TIMEOUT_S)
            check(ok, "pause %d: after pausing at the wrap (to frame %d) the 3D view shows the timeline's frame (view %r, timeline %d, was %d)"
                  % (n, state["wrapped_to"], geo_frame(), app.timelineGetTime(), timeline))

        frame = app.timelineGetTime()
        pv().seek(frame)
        ok = yield ("until", lambda: geo_frame() == app.timelineGetTime(), POLL_TIMEOUT_S)
        check(ok, "a seek to the timeline's own frame leaves the view on it (%r, %d)" % (geo_frame(), app.timelineGetTime()))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
