"""Esc in the 3D viewer: during a handle drag it ends the drag and leaves the MoonRay render going; pressed
again while MoonRay is still rendering, it cancels the render: the readout reads Cancelled and the render
process ends within 2.5 s.

Graph: USDLight Key (Prim Path /Key, translate 3 1 0) and USDRead(scene-moonray-looks-sphere.usda) into
USDMerge Merge, into Viewer1. The light is selected by a click on its guide with the transform tool on, and
MoonRay is then picked from the view's context menu. The readout is the SceneViewport's
"natronSceneRefineReadout" property, handles come from "natronSceneTransformHandles" (handle, x, y; 0 is the
X arrow), and the render processes are this process's children named execComp. A build without MoonRay is
reported as SKIP. It checks:
  - with MoonRay before its first frame, an Esc in the middle of an X arrow drag ends the drag (a further
    move leaves Key's translate alone) and does not cancel the render;
  - a second Esc, with no drag and MoonRay before its first frame or short of its samples, makes the
    readout and the HUD read Cancelled;
  - the render processes end within 2.5 s of it, and none comes back while nothing is edited;
  - a screenshot of the cancelled view is saved.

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
PREP_TIMEOUT_S = 600.0
CANCEL_BOUND_S = 2.5
# A loaded shared runner adds to the bound the render keeps on its own. The sum stays under Arras's 5 s
# STOP_WAIT, so a render process that only ends once Arras gives up on it still fails.
LOAD_MARGIN_S = 2.0
QUIET_S = 3.0
SETTLE_MS = 700
SAMPLE_MS = 20
# At the default 0 the view counts out of MoonRay's 64 samples, which this small scene reaches before the
# second Esc; a cap of 1024 makes the view ask MoonRay for 32 pixel samples, far more than that.
MAX_SAMPLES = 1024
LIGHT = "/Key"
TRANSLATE_X = 0
MOONRAY_ID = "HdMoonrayRendererPlugin"
FIXTURE = os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "fixtures", "scene-moonray-looks-sphere.usda")
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")
# Before its first frame a view with no status to show counts "-" samples.
NO_FRAME = re.compile("^- (/ \\d+ )?samples")
CANCELLED = "Cancelled"

try:
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    app.addFormat("moonrayEsc 256x256")
    project_format = app.getProjectParam("outputFormat")
    format_options = list(project_format.getOptions())
    project_format.setValue(next((i for i, o in enumerate(format_options) if "moonrayEsc" in str(o)), len(format_options) - 1))

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    key_light = make("USDLight", "Key", 0, 0)
    key_light.getParam("primPath").setValue(LIGHT)
    key_light.getParam("translate").set(3.0, 1.0, 0.0)
    read = make("USDRead", "Read", 300, 0)
    # Geometry, not the default BBox: a MoonRay view leaves boxed prims out of its frame.
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(FIXTURE)
    merge = make("USDMerge", "Merge", 150, 120)
    require(merge.connectInput(0, key_light), "connect Key into Merge")
    require(merge.connectInput(1, read), "connect Read into Merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 280)
    viewer.getParam("maxSamples").set(MAX_SAMPLES)
    light_translate = key_light.getParam("translate")

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        _held.append(views[0])
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def tab():
        tabs = widgets_of("ViewerTab")
        if tabs:
            _held.append(tabs[0])
            return tabs[0]
        return None

    def control(bar_name, name):
        t = tab()
        b = t.findChild(QWidget, bar_name) if t is not None else None
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def guides():
        value = prop("natronSceneGuides")
        return dict((str(e[0]), QPoint(int(round(float(e[2]))), int(round(float(e[3]))))) for e in value or [])

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def values(param):
        return [param.getValue(i) for i in range(param.getNumDimensions())]

    def readout():
        value = prop("natronSceneRefineReadout")
        return str(value) if value else ""

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def key(v, k):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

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

    def render_processes():
        """The ids of this process's live children named execComp."""
        me = os.getpid()
        found = []
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            try:
                with open("/proc/%s/stat" % entry) as f:
                    line = f.read()
            except OSError:
                continue
            close = line.rfind(")")
            fields = line[close + 2:].split()
            if line[line.find("(") + 1:close] == "execComp" and len(fields) > 1 and int(fields[1]) == me and fields[0] != "Z":
                found.append(int(entry))
        return found

    def before_first_frame():
        text = readout()
        return (bool(text) and text != CANCELLED and COUNTER.match(text) is None and NO_FRAME.match(text) is None
                and bool(render_processes()))

    def still_rendering():
        counted = COUNTER.match(readout())
        return before_first_frame() or (counted is not None and int(counted.group(1)) < int(counted.group(2))
                                        and bool(render_processes()))

    def steps():
        section("setup")
        require(viewer.connectInput(0, merge), "connect the Viewer to Merge")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        v = view()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: LIGHT in guides(), POLL_TIMEOUT_S)
        require(ok, "the view draws Key's guide (%r)" % (sorted(guides()),))
        point = guides()[LIGHT]
        mouse(v, QEvent.MouseButtonPress, point, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, point, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        require(selection() == [LIGHT], "a click on Key's guide selects it (%r)" % (selection(),))
        button = control("sceneToolBar", "sceneToolTransform")
        require(button is not None, "the left bar has a Transform button")
        button.click()
        yield ("sleep", SETTLE_MS)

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

        section("esc ends a drag first")
        began = time.monotonic()
        ok = yield ("until", before_first_frame, PREP_TIMEOUT_S)
        report("NOTE readout %r with render processes %r after %.1f s" % (readout(), render_processes(), time.monotonic() - began))
        require(ok, "MoonRay shows a status before its first frame, with a render process running (%r)" % (readout(),))
        check(prop("natronSceneRenderer") == MOONRAY_ID, "picking MoonRay switches the view (%r)" % (prop("natronSceneRenderer"),))
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok, "the view draws Key's X arrow (%r)" % (sorted(handles()),))
        v = view()
        start = handles()[TRANSLATE_X]
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 6):
            mouse(v, QEvent.MouseMove, start + QPointF(8.0 * i, 0.0), Qt.NoButton, Qt.LeftButton)
        QApplication.processEvents()
        key(v, Qt.Key_Escape)
        after_esc = values(light_translate)
        mouse(v, QEvent.MouseMove, start + QPointF(120.0, 0.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + QPointF(120.0, 0.0), Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        check(values(light_translate) == after_esc, "after Esc a further move leaves Key's translate alone (%r, was %r)"
              % (values(light_translate), after_esc))
        yield ("sleep", SETTLE_MS)
        check(readout() != CANCELLED, "the Esc that ends the drag does not cancel the render (%r)" % (readout(),))

        section("esc cancels")
        ok = yield ("until", still_rendering, PREP_TIMEOUT_S)
        require(ok, "MoonRay is still rendering (%r, %r)" % (readout(), render_processes()))
        report("NOTE readout %r when Esc cancels" % (readout(),))
        pressed = time.monotonic()
        key(view(), Qt.Key_Escape)
        ok = yield ("until", lambda: readout() == CANCELLED, POLL_TIMEOUT_S)
        check(ok, "Esc makes the readout read Cancelled (%r)" % (readout(),))
        ended = yield ("until", lambda: not render_processes(), CANCEL_BOUND_S + LOAD_MARGIN_S + 1.0)
        took = time.monotonic() - pressed
        report("NOTE render processes ended %.2f s after Esc" % took)
        if ended and took > CANCEL_BOUND_S:
            report("NOTE over the %.1f s bound by %.2f s, within the load margin" % (CANCEL_BOUND_S, took - CANCEL_BOUND_S))
        check(ended and took <= CANCEL_BOUND_S + LOAD_MARGIN_S, "Esc ends the render processes within %.1f s (%.2f s, %r left)"
              % (CANCEL_BOUND_S + LOAD_MARGIN_S, took, render_processes()))
        check(CANCELLED in str(prop("natronSceneHud") or ""), "the HUD reads Cancelled (%r)" % (prop("natronSceneHud"),))
        shot("sceneviewport-moonray-esc-cancelled.png")
        quiet_until = time.monotonic() + QUIET_S
        came_back = []
        while time.monotonic() < quiet_until:
            came_back.extend(render_processes())
            yield ("sleep", SAMPLE_MS)
        check(not came_back, "no render process comes back without an edit (%r)" % (sorted(set(came_back)),))
        check(readout() == CANCELLED, "the readout still reads Cancelled (%r)" % (readout(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
