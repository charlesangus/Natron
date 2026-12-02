"""No transform widget on native geometry: in a geometry view the selected prims are a display of the
geometry, so the Transform tool shows no handles on them and a drag over them makes no node. Only a
geometry node's own handles edit it, and with no GeoTransform upstream there are none.

Graph: GeoPrimitive Cube (cube) -> Viewer1, with the Owner transform target. A click with the
Select tool in Objects mode selects the cube; then, with the Transform tool,
natronSceneTransformHandles (the handles drawn) must stay empty and a drag from the cube's centre
must leave the graph's nodes as they were.

Checked first on Storm, which draws the geometry from the scene index, then on Cycles, which
renders it from the natrongeo layer staged on the stage, where the prims are stage prims the
transform widget could otherwise take. Skips the Cycles part (exit 0 on the Storm checks) when the
Renderer submenu has no available Cycles entry.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
REFINE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DEFAULT_NAVIGATION_PRESET = 0
OWNER = 0
STORM_ID = "HdStormRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
MAX_SAMPLES = 4
CUBE = 2
DRAG_STEPS = 10
DRAG_PIXELS = 80.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    transform_target = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(transform_target is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_target = transform_target.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)
    transform_target.setValue(OWNER)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)
    max_samples = viewer.getParam("maxSamples")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def control(bar_name, name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        b = tabs[0].findChild(QWidget, bar_name)
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def click(pos):
        v = view()
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def drag(start, offset):
        v = view()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(v, QEvent.MouseMove, start + offset * (float(i) / DRAG_STEPS), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + offset, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, Qt.NoModifier)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def selection():
        value = prop("natronSceneSelection")
        return [str(p) for p in value] if value else []

    def drawn_handles():
        value = prop("natronSceneTransformHandles")
        return list(value) if value else []

    def node_names():
        return sorted(n.getScriptName() for n in app.getChildren())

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

    def close_menus():
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()

    def pick_renderer(label_start):
        """Steps that pick the first Renderer submenu entry whose label starts with label_start;
        return False when the build has none that can render."""
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
            gui.raise_()
        QApplication.processEvents()
        state = {}
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        require(ok, "the view's context menu opens")
        menu = popup()
        _held.append(menu)
        found = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
        require(bool(found), "the context menu has a Renderer submenu")
        action = found[0]
        _held.append(action)
        sub = action.menu()
        _held.append(sub)
        menu.setActiveAction(action)
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        found = [a for a in sub.actions() if a.text().replace("&", "").startswith(label_start)]
        usable = bool(found) and found[0].isEnabled() and "unavailable" not in found[0].text()
        if usable:
            found[0].trigger()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return usable

    def guard(label):
        """Steps that select the cube in Objects mode, then check the Transform tool on it."""
        pick_tool("sceneToolSelect", "Select")
        pick_tool("geoPickObjects", "Objects")
        key(Qt.Key_A)
        yield settle()
        v = view()
        centre = QPointF(v.width() * 0.5, v.height() * 0.5)
        click(centre)
        ok = yield ("until", lambda: len(selection()) > 0, POLL_TIMEOUT_S)
        require(ok, "%s: a click on the cube selects it (%r)" % (label, prop("natronSceneSelection")))
        report("NOTE %s selection %r" % (label, selection()))

        pick_tool("sceneToolTransform", "Transform")
        yield settle()
        yield settle()
        check(drawn_handles() == [], "%s: the Transform tool draws no handles on the selected cube (%r)"
              % (label, drawn_handles()[:3]))
        shot("m625-handle-guard-%s.png" % label.lower())

        before = node_names()
        drag(centre, QPointF(DRAG_PIXELS, 0.0))
        yield settle()
        yield settle()
        after = node_names()
        check(after == before, "%s: a Transform drag over the cube makes no node (%r, then %r)" % (label, before, after))
        check(drawn_handles() == [], "%s: still no handles after the drag (%r)" % (label, drawn_handles()[:3]))
        pick_tool("sceneToolSelect", "Select")
        yield settle()

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(viewer.connectInput(0, cube), "connect the Viewer to the Cube")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view shows the cube (%r)" % (prop("natronSceneError"),))

        section("Storm")
        require(prop("natronSceneRenderer") == STORM_ID, "the view starts on Storm (%r)" % (prop("natronSceneRenderer"),))
        yield from guard("Storm")

        section("Cycles")
        usable = yield from pick_renderer("Cycles")
        if not usable:
            report("SKIP Cycles is not available in this build")
        else:
            ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID, POLL_TIMEOUT_S)
            require(ok, "picking Cycles switches the view (%r)" % (prop("natronSceneRenderer"),))
            if max_samples is not None:
                max_samples.setValue(MAX_SAMPLES)
            ok = yield ("until", lambda: bool(prop("natronGeoLayerStaged", False)), POLL_TIMEOUT_S)
            require(ok, "Cycles renders the cube from the staged natrongeo layer")
            ok = yield ("until", lambda: (prop("natronSceneDrawnSamples", 0) or 0) >= 1, REFINE_TIMEOUT_S)
            require(ok, "Cycles draws a frame (%r)" % (prop("natronSceneDrawnSamples"),))
            yield from guard("Cycles")

            usable = yield from pick_renderer("Storm")
            require(usable, "the Renderer submenu has Storm")
            ok = yield ("until", lambda: prop("natronSceneRenderer") == STORM_ID, POLL_TIMEOUT_S)
            check(ok, "picking Storm switches the view back (%r)" % (prop("natronSceneRenderer"),))

        navigation.setValue(original_navigation)
        transform_target.setValue(original_target)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
