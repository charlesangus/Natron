"""Without a render thread, a 3D viewer that is floated or closes while another thread
holds the engine lifecycle section never waits for it on the main thread
(M709 - Non-Blocking Unthreaded Viewer Close).

NATRON_SCENE_VIEWPORT_UNTHREADED=1, set before the first scene view is made, keeps the scene views
on the main thread, as on a platform without threaded GL. Graph: USDCube into Viewer1. Once the
cube is drawn (natronSceneRenderThread false), the script has another thread hold the engine
lifecycle section (natronSceneHoldEngineLifecycleMs), as a render delegate ending its session
would, and triggers Cache > Free GPU Memory so that the view's engine build waits on it. Then:
  - float: Viewer1's tab goes to a pane of its own, which is floated. The view's GL context lives
    on an offscreen surface of its own and survives the move (natronGlInitCount unchanged), so no
    engine is set aside (natronSceneEnginesBuried stays 0). floatPane returns within
    FLOAT_PANE_BUDGET_MS, a timer started before the float keeps firing within BUDGET_MS while the
    section stays held,
    and once it is let go the floated view builds its engine and draws the cube again;
  - close: the section is held again, the build owed again, and Viewer1 is deleted. The delete
    returns within BUDGET_MS, a timer started before the delete keeps firing within BUDGET_MS
    through the release and while the section stays held, and once it is let go the engines set
    aside are destroyed. A new Viewer then draws the cube.
Natron must not crash on the way.

With NATRON_MAIN_HEARTBEAT=1 the main thread's longest gap over each held stretch is reported too.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

os.environ["NATRON_SCENE_VIEWPORT_UNTHREADED"] = "1"

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
# Longer than all the polls made while it is held put together, so that it never runs out before
# the script lets it go.
HOLD_MS = 120000
HELD_S = 2.0
BUDGET_MS = 100.0
# CI runners (software GL under Xvfb) pay Qt's reparent plus a new native window and GL context
# to float a pane, measured at 83-145 ms there; this is a CI-runner budget.
FLOAT_PANE_BUDGET_MS = 175.0
TICK_MS = 10

# Natron looks for it until it is set, so setting it here is early enough. The main-thread
# heartbeat is read at startup and has to come from the launcher.
os.environ.setdefault("NATRON_FLOAT_PANE_TRACE", "1")

try:
    from PySide6.QtCore import QObject, Qt, QTimer
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QMainWindow

    from guitest import (check, class_name, finish, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    cube = app.createNode("USDCube")
    require(cube is not None, "create USDCube", plugin_problem("USDCube"))
    cube.setPosition(0, 0)

    _toggle = [0]

    def make_viewer():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 150)
        require(viewer.connectInput(0, cube), "connect the Viewer to the USDCube")
        return viewer.getScriptName()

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

    def deferred():
        return bool(prop("natronSceneEngineDeferred"))

    def buried():
        instance = QApplication.instance()
        value = instance.property("natronSceneEnginesBuried") if instance is not None else None
        return int(value or 0)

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

    def gap_report(label):
        hb = poke("natronMainGapSample")
        if hb is not None:
            report("NOTE %s: longest main-thread gap %.1f ms, %d over 100 ms"
                   % (label, float(hb.property("natronMainGapMaxMs") or 0.0),
                      len(hb.property("natronMainGapsOver100") or [])))

    def hold_lifecycle(ms):
        v = view()
        if v is None:
            return False
        v.setProperty("natronSceneHoldEngineLifecycleMs", ms)
        return True

    def trigger_free_gpu_memory():
        for window in QApplication.topLevelWidgets():
            if not isinstance(window, QMainWindow):
                continue
            for a in window.findChildren(QAction):
                if a.text().replace("&", "") == "Free GPU Memory":
                    a.trigger()
                    return True
        return False

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def pane_name_of_view():
        pane = ancestor_of_class(view(), "TabWidget")
        return pane.objectName() if pane is not None else None

    def view_floating():
        v = view()
        return v is not None and ancestor_of_class(v, "FloatingWidget") is not None

    def hold_and_owe_build(label):
        """Holds the section and lets the view's engine go, so that its build waits on the section."""
        require(hold_lifecycle(HOLD_MS), "%s: the scene view is up to hold the section" % label)
        require(trigger_free_gpu_memory(), "the Cache menu has a Free GPU Memory action")
        ok = yield ("until", deferred, POLL_TIMEOUT_S)
        require(ok, "%s: the view's engine build waits on the held section" % label)

    def start_ticks():
        """A timer firing every TICK_MS from now: the times it fired, and the timer."""
        ticks = [time.perf_counter()]
        timer = QTimer()
        timer.setInterval(TICK_MS)
        timer.timeout.connect(lambda: ticks.append(time.perf_counter()))
        timer.start()
        return ticks, timer

    def held_stretch(label, ticks, timer, mark):
        """Lets the timer run for HELD_S more, then checks the longest gap since mark (a perf_counter time)."""
        yield ("sleep", int(HELD_S * 1000))
        timer.stop()
        full = max([(y - x) * 1000.0 for x, y in zip(ticks, ticks[1:])] or [float("inf")])
        after = [mark] + [t for t in ticks if t > mark]
        longest = max([(y - x) * 1000.0 for x, y in zip(after, after[1:])] or [float("inf")])
        report("NOTE %s: %d ticks over the release and %.1f s held, longest gap %.1f ms from before the release,"
               " %.1f ms after it" % (label, len(ticks), HELD_S, full, longest))
        check(len(after) > 2 and longest < BUDGET_MS,
              "%s: the event loop turns within %d ms after the release and while the section is held"
              " (longest gap %.1f ms)" % (label, BUDGET_MS, longest))
        gap_report(label)

    def steps():
        viewer_name = make_viewer()
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the cube (%r)" % (prop("natronSceneError"),))
        require(prop("natronSceneRenderThread") is False,
                "the scene view draws without a render thread (natronSceneRenderThread %r)"
                % (prop("natronSceneRenderThread"),))
        yield ("sleep", SETTLE_MS)
        check(buried() == 0, "no engine is set aside before the section is held (%d)" % buried())
        if heartbeat() is None:
            report("NOTE no natronMainHeartbeat; run with NATRON_MAIN_HEARTBEAT=1 to report main-thread gaps")
        shot("m709-before.png")

        section("float")
        yield from hold_and_owe_build("float")
        home = pane_name_of_view()
        require(home is not None, "float: the scene view is in a pane")
        split = app.getTabWidget(home).splitHorizontally()
        require(split is not None, "float: split the %s pane" % home)
        split_name = split.getScriptName()
        split = None
        require(app.moveTab(viewer_name, app.getTabWidget(split_name)),
                "float: move %s into a pane of its own" % viewer_name)
        yield ("sleep", SETTLE_MS)
        inits = prop("natronGlInitCount")
        poke("natronMainGapReset")
        ticks, timer = start_ticks()
        started = time.perf_counter()
        app.getTabWidget(split_name).floatPane()
        float_ms = (time.perf_counter() - started) * 1000.0
        check(
            float_ms < FLOAT_PANE_BUDGET_MS,
            "float: floatPane returns within %d ms (%.1f ms)" % (FLOAT_PANE_BUDGET_MS, float_ms),
        )
        if float_ms >= FLOAT_PANE_BUDGET_MS:
            report("NOTE floatPane timings: %s" % (QApplication.instance().property("natronFloatPaneTrace") or "none"))
        ok = yield ("until", view_floating, POLL_TIMEOUT_S)
        require(ok, "float: the scene view is in a floating window")
        check(prop("natronGlInitCount") == inits,
              "float: the view keeps its GL context (natronGlInitCount %r -> %r)" % (inits, prop("natronGlInitCount")))
        poke("natronMainGapReset")
        mark = time.perf_counter()
        yield from held_stretch("float", ticks, timer, mark)
        check(buried() == 0, "float: no engine is set aside while the section is held (%d)" % buried())
        check(deferred(), "float: the view's engine build still waits on the held section")
        shot("m709-float-held.png")
        check(hold_lifecycle(0), "float: the scene view is up to let the section go")
        ok = yield ("until", lambda: not deferred() and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "float: the floated view builds its engine and draws the cube (%r)"
              % (prop("natronSceneError"),))
        check(buried() == 0, "float: no engine was set aside (%d)" % buried())
        check(app.moveTab(viewer_name, app.getTabWidget(home)),
              "float: moveTab puts %s back in %s" % (viewer_name, home))
        ok = yield ("until", lambda: view() is not None and not view_floating() and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "float: the redocked view draws the cube")
        check(prop("natronGlInitCount") == inits,
              "float: the redocked view keeps its GL context (natronGlInitCount %r -> %r)"
              % (inits, prop("natronGlInitCount")))
        yield ("sleep", SETTLE_MS)

        section("close")
        yield from hold_and_owe_build("close")
        doomed = app.getNode(viewer_name)
        require(doomed is not None, "close: %s exists" % viewer_name)
        poke("natronMainGapReset")
        ticks, timer = start_ticks()
        started = time.perf_counter()
        doomed.destroy(False)
        close_ms = (time.perf_counter() - started) * 1000.0
        doomed = None
        poke("natronMainGapReset")
        mark = time.perf_counter()
        check(close_ms < BUDGET_MS, "close: deleting %s returns within %d ms (%.1f ms)" % (viewer_name, BUDGET_MS, close_ms))
        ok = yield ("until", lambda: buried() > 0, POLL_TIMEOUT_S)
        check(ok, "close: the engines the closed view could not destroy are set aside (%d)" % buried())
        yield from held_stretch("close", ticks, timer, mark)
        check(buried() > 0, "close: they stay set aside while the section is held (%d)" % buried())

        section("close let go")
        viewer_name = make_viewer()
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "close let go: the new viewer's scene view is up")
        check(hold_lifecycle(0), "close let go: the new scene view is up to let the section go")
        ok = yield ("until", lambda: buried() == 0, POLL_TIMEOUT_S)
        check(ok, "close let go: the closed view's engines are destroyed once the section is let go (%d)" % buried())
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "close let go: the new viewer draws the cube (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        shot("m709-after.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
