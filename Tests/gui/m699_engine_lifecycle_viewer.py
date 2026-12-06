"""A held engine lifecycle section holds up neither paints nor clicks in the 3D viewer
(M699 - Non-Blocking Viewport Engine Build).

Graph: USDCube into Viewer1. Once the cube is drawn the script has another thread hold the engine
lifecycle section (the SceneViewport's natronSceneHoldEngineLifecycleMs test property), as a
render delegate ending its session would, and triggers Cache > Free GPU Memory, which lets the
view's engine go and owes a new one. While the section is held:
  - natronSceneEngineDeferred is set, natronSceneEngineDeferrals counts the deferred builds and
    the "Updating scene" cue (natronSceneStaleCueText) is up;
  - each synchronous repaint of the view and each turn of the main thread's event loop stays
    within the frame budget;
  - a click on the cube selects nothing yet and waits in natronSceneDeferredClicks.
Then the section is let go: the view builds its engine and draws the cube again, the deferral
count goes back to 0, the engines Free GPU Memory could not destroy are gone, and the click made
while the section was held leaves the queue (natronSceneDeferredClickOutcome "picked") and selects
the cube.

With NATRON_MAIN_HEARTBEAT=1 the main thread's longest gap over the held stretch is checked too.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
# Long past every check made while it is held, and let go by the script well before.
HOLD_MS = 20000
HELD_S = 2.0
BUDGET_MS = 100.0
TICK_MS = 10

try:
    from PySide6.QtCore import QEvent, QObject, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    cube = app.createNode("USDCube")
    require(cube is not None, "create USDCube", plugin_problem("USDCube"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    cube.setPosition(0, 0)
    viewer.setPosition(0, 150)

    _toggle = [0]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def deferred():
        return bool(prop("natronSceneEngineDeferred"))

    def deferrals():
        return int(prop("natronSceneEngineDeferrals") or 0)

    def queued_clicks():
        return int(prop("natronSceneDeferredClicks") or 0)

    def click_outcome():
        return str(prop("natronSceneDeferredClickOutcome") or "")

    def heartbeat():
        """Natron's main-thread heartbeat, there when NATRON_MAIN_HEARTBEAT=1."""
        instance = QApplication.instance()
        return instance.findChild(QObject, "natronMainHeartbeat", Qt.FindDirectChildrenOnly) if instance is not None else None

    def poke(name):
        # Qt reports a property change only when the value differs.
        _toggle[0] += 1
        hb = heartbeat()
        if hb is not None:
            hb.setProperty(name, _toggle[0])
        return hb

    def hold_lifecycle(ms):
        view().setProperty("natronSceneHoldEngineLifecycleMs", ms)

    def trigger_free_gpu_memory():
        for window in QApplication.topLevelWidgets():
            if not isinstance(window, QMainWindow):
                continue
            for a in window.findChildren(QAction):
                if a.text().replace("&", "") == "Free GPU Memory":
                    a.trigger()
                    return True
        return False

    def click_centre():
        v = view()
        pos = v.rect().center()
        for kind, button, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton, Qt.LeftButton),
                                      (QEvent.MouseButtonRelease, Qt.LeftButton, Qt.NoButton)):
            event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.NoModifier)
            QApplication.sendEvent(v, event)

    def timed_repaint():
        started = time.perf_counter()
        view().repaint()
        return (time.perf_counter() - started) * 1000.0

    def steps():
        require(viewer.connectInput(0, cube), "connect the Viewer to the USDCube")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the cube (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        require(not selection(), "nothing is selected before the click (%r)" % (selection(),))
        check(not deferred() and deferrals() == 0, "no engine build is deferred before the section is held")
        shot("m699-before.png")

        section("lifecycle held")
        if heartbeat() is None:
            report("NOTE no natronMainHeartbeat; run with NATRON_MAIN_HEARTBEAT=1 to check main-thread gaps")
        poke("natronMainGapReset")
        hold_lifecycle(HOLD_MS)
        require(trigger_free_gpu_memory(), "the Cache menu has a Free GPU Memory action")
        ok = yield ("until", deferred, POLL_TIMEOUT_S)
        require(ok, "the view defers its engine build while the section is held")
        ok = yield ("until", lambda: bool(prop("natronSceneStaleCueText")), POLL_TIMEOUT_S)
        check(ok, "the Updating scene cue is up while the build is deferred (%r)" % (prop("natronSceneStaleCueText"),))
        click_centre()

        # The event loop turns and the view repaints within the budget the whole time it is held.
        ticks = []
        timer = QTimer()
        timer.setInterval(TICK_MS)
        timer.timeout.connect(lambda: ticks.append(time.perf_counter()))
        timer.start()
        repaints = []
        held_until = time.time() + HELD_S
        while time.time() < held_until:
            repaints.append(timed_repaint())
            yield ("sleep", 50)
        timer.stop()
        gaps = [(b - a) * 1000.0 for a, b in zip(ticks, ticks[1:])]
        longest_gap = max(gaps) if gaps else float("inf")
        longest_repaint = max(repaints) if repaints else float("inf")
        report("NOTE held for %.1f s: %d repaints, longest %.1f ms; %d ticks, longest gap %.1f ms"
               % (HELD_S, len(repaints), longest_repaint, len(ticks), longest_gap))
        check(len(ticks) > 1 and longest_gap < BUDGET_MS,
              "the event loop turns within %d ms while the section is held (longest gap %.1f ms)" % (BUDGET_MS, longest_gap))
        check(longest_repaint < BUDGET_MS,
              "every repaint takes under %d ms while the section is held (longest %.1f ms)" % (BUDGET_MS, longest_repaint))
        hb = poke("natronMainGapSample")
        if hb is not None:
            over = hb.property("natronMainGapsOver100") or []
            check(not over, "no main-thread gap over 100 ms while the section is held (longest %.1f ms, %d over)"
                  % (float(hb.property("natronMainGapMaxMs") or 0.0), len(over)))
        check(deferred(), "the engine build is still deferred")
        check(deferrals() > 0, "natronSceneEngineDeferrals counts the deferred builds (%d)" % deferrals())
        check(bool(prop("natronSceneStaleCueText")), "the Updating scene cue stays up (%r)" % (prop("natronSceneStaleCueText"),))
        check(not selection(), "the click selects nothing while the section is held (%r)" % (selection(),))
        check(queued_clicks() == 1, "the click waits in the queue while the section is held (%d queued, last outcome %r)"
              % (queued_clicks(), click_outcome()))
        shot("m699-held.png")

        section("lifecycle let go")
        hold_lifecycle(0)
        ok = yield ("until", lambda: not deferred() and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "the view builds its engine and draws once the section is let go")
        ok = yield ("until", lambda: queued_clicks() == 0, POLL_TIMEOUT_S)
        check(ok, "the click made while the section was held is taken off the queue (%d queued)" % queued_clicks())
        check(click_outcome() == "picked" and bool(selection()),
              "the click made while the section was held selects the cube (%r, outcome %r)" % (selection(), click_outcome()))
        check(deferrals() == 0, "natronSceneEngineDeferrals is back to 0 (%d)" % deferrals())
        ok = yield ("until", lambda: not prop("natronSceneEnginesRetired"), POLL_TIMEOUT_S)
        check(ok, "the engines Free GPU Memory could not destroy are gone")
        ok = yield ("until", lambda: not prop("natronSceneStaleCueText"), POLL_TIMEOUT_S)
        check(ok, "the Updating scene cue goes (%r)" % (prop("natronSceneStaleCueText"),))
        yield ("sleep", SETTLE_MS)
        shot("m699-after.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
