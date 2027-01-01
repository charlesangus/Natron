"""MoonRay status in the 3D viewer: while MoonRay has no frame to show yet, the scene view's refinement
readout names where its render is; once frames come, it counts their samples.

USDRead1 reads Tests/fixtures/scene-moonray-looks-sphere.usda into Viewer1. MoonRay is picked from the
view's context menu. The readout is the SceneViewport's "natronSceneRefineReadout" property, the text
the view's HUD shows after its time. A build without MoonRay is reported as SKIP. It checks:
  - before the first samples count, the readout shows a status that is not a samples count;
  - the readout then shows the "N / M samples" form;
  - screenshots of the view on the status and on the first count are saved.

The project format is small: every image lives in /dev/shm while a delegate may read it.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 90.0
STARTUP_TIMEOUT_S = 60.0
# Wall-clock seconds: MoonRay on a CI runner can take minutes to its first frame.
REFINE_TIMEOUT_S = 600.0
SAMPLE_MS = 20
MAX_SAMPLES = 4
MOONRAY_ID = "HdMoonrayRendererPlugin"
FIXTURE = os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "fixtures", "scene-moonray-looks-sphere.usda")
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")
# Before its first frame a view with no status to show counts "-" samples.
NO_FRAME = re.compile("^- (/ \\d+ )?samples")

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, shot, widgets_of

    app.addFormat("moonrayStatus 256x256")
    project_format = app.getProjectParam("outputFormat")
    format_options = list(project_format.getOptions())
    project_format.setValue(next((i for i, o in enumerate(format_options) if "moonrayStatus" in str(o)), len(format_options) - 1))

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.setPosition(0, 0)
    # Geometry, not the default BBox: a MoonRay view leaves boxed prims out of its frame.
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(FIXTURE)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 150)
    # At the default 0 the 3D view counts only a delegate's own samples, which MoonRay reports none of.
    viewer.getParam("maxSamples").set(MAX_SAMPLES)

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            guis[0].activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def post_context_menu(v, state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, post)

    def open_renderer_submenu(state):
        activate_main_window()
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        menu = popup()
        _held.append(menu)
        found = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
        if not found:
            return None
        _held.append(found[0])
        sub = found[0].menu()
        _held.append(sub)
        menu.setActiveAction(found[0])
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        return sub

    def finish_menu(state):
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

    def readout():
        value = prop("natronSceneRefineReadout")
        return str(value) if value else ""

    def steps():
        require(viewer.connectInput(0, read), "connect the Viewer to USDRead1")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the sphere")

        state = {}
        sub = yield from open_renderer_submenu(state)
        require(sub is not None, "the context menu has a Renderer submenu")
        found = [a for a in sub.actions() if a.text().replace("&", "").lower().startswith("moonray")]
        if not found or not found[0].isEnabled() or "unavailable" in found[0].text():
            yield from finish_menu(state)
            report("SKIP MoonRay is not available in this build")
            return
        found[0].trigger()
        yield from finish_menu(state)

        statuses = []
        first_counter = None
        began = time.monotonic()
        deadline = began + REFINE_TIMEOUT_S
        while time.monotonic() < deadline:
            text = readout()
            if COUNTER.match(text):
                first_counter = text
                shot("sceneviewport-moonray-status-counter.png")
                break
            if text and not NO_FRAME.match(text) and (not statuses or statuses[-1] != text):
                statuses.append(text)
                if len(statuses) == 1:
                    shot("sceneviewport-moonray-status-before.png")
            yield ("sleep", SAMPLE_MS)
        report("NOTE statuses shown before the first frame, in order: %r, first counter %r after %.0f s"
               % (statuses, first_counter, time.monotonic() - began))
        check(prop("natronSceneRenderer") == MOONRAY_ID, "picking MoonRay switches the view (%r)" % (prop("natronSceneRenderer"),))
        check(not prop("natronSceneRendererError"), "no renderer error (%r)" % (prop("natronSceneRendererError"),))
        check(len(statuses) > 0, "the readout shows a status before the first frame (%r)" % (statuses,))
        check(all("samples" not in s for s in statuses),
              "no status before the first frame is a samples count (%r)" % (statuses,))
        check(first_counter is not None, "the readout then shows the samples form (%r)" % (readout(),))
        check(first_counter is None or first_counter in str(prop("natronSceneHud") or ""),
              "the HUD shows the readout (%r)" % (prop("natronSceneHud"),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
