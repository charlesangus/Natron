"""GeoScatter's projection plane in the 3D view: with Generate on On Projection Plane and Show
Projection Plane on, the open panel enables the node handle tool, the plane draws a transform
handle and a drag of its X arrow moves Plane Translate along X, as one undo step: a single Edit >
Undo puts the whole drag back. Turning Show Projection Plane off,
or going back to By Density, takes the handle away.

Graph: GeoPrimitive Grid (grid) into GeoScatter Scatter, with Viewer1 on Scatter. Handles are read
from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis, kind 0 translate).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
GRID = 1
BY_DENSITY = 0
ON_PROJECTION_PLANE = 3
TRANSLATE_X = 0

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    grid = make("GeoPrimitive", "Grid", 0, 0)
    grid.getParam("type").setValue(GRID)
    scatter = make("GeoScatter", "Scatter", 0, 120)
    require(scatter.connectInput(0, grid), "connect Grid into Scatter")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 280)
    generate = scatter.getParam("generate")
    show = scatter.getParam("showProjectionPlane")
    plane_translate = scatter.getParam("planeTranslate")
    require(generate is not None and show is not None and plane_translate is not None,
            "Scatter has generate, showProjectionPlane and planeTranslate parameters")
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("planeScale").set(1.0, 1.0, 1.0)
    scatter.getParam("densityScale").setValue(50.0)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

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

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def tool():
        return str(prop("natronSceneTransformTool"))

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def drag_handle(v, handle, offset, steps=10):
        pixels = handles()
        if handle not in pixels:
            return False
        start = pixels[handle]
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + offset * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + offset, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return True

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def wait_scene(what):
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene is drawn again within %ds after %s (%r)" % (POLL_TIMEOUT_S, what, prop("natronSceneError")))
        yield settle()
        return ok

    def values(param):
        return [param.getValue(i) for i in range(param.getNumDimensions())]

    def changed(a, b):
        return any(abs(x - y) > 1e-4 for x, y in zip(a, b))

    def only_x_changed(after, before):
        return changed(after[0:1], before[0:1]) and not changed(after[1:], before[1:])

    def edit_undo():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            report("NOTE undoing %r" % (a.text(),))
                            a.trigger()
                            QApplication.processEvents()
                            return True
        return False

    def open_panel(node):
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(node, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(graphs, "the node graph is on screen")
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def steps():
        require(viewer.connectInput(0, scatter), "connect the Viewer to Scatter")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scatter (%r)" % (prop("natronSceneError"),))
        report("NOTE scene view %dx%d" % (v.width(), v.height()))

        section("By Density: no projection plane handle")
        open_panel(scatter)
        yield settle()
        node_handle = control("sceneToolBar", "sceneToolNodeHandle")
        require(node_handle is not None, "the left bar has a node handle button")
        yield settle()
        check(not node_handle.isEnabled() or TRANSLATE_X not in handles(),
              "By Density offers no plane handle (%r)" % (sorted(handles()),))

        section("On Projection Plane with Show Projection Plane on")
        generate.setValue(ON_PROJECTION_PLANE)
        show.setValue(True)
        yield from wait_scene("switching to On Projection Plane")
        ok = yield ("until", lambda: node_handle.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Scatter's open panel enables the node handle tool")
        if tool() != "nodeHandle":
            node_handle.click()
        yield settle()
        check(tool() == "nodeHandle", "the node handle tool is picked (got %r)" % (tool(),))
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "the projection plane draws its handle (%r)" % (sorted(handles()),))
        shot("m742-projection-plane.png")
        before = values(plane_translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(60.0, 0.0)), "the plane's X arrow is drawn")
        yield from wait_scene("the plane drag")
        dragged = values(plane_translate)
        check(only_x_changed(dragged, before),
              "a drag moves Plane Translate along X (%r -> %r)" % (before, dragged))
        # The drag sends ten moves; were each its own step, one undo would leave X short of before.
        check(edit_undo(), "Edit > Undo is available after the drag")
        ok = yield ("until", lambda: not changed(values(plane_translate), before), POLL_TIMEOUT_S)
        check(ok, "one undo puts Plane Translate back (%r -> %r -> %r)" % (before, dragged, values(plane_translate)))
        yield from wait_scene("undoing the drag")

        section("Show Projection Plane off, then By Density")
        show.setValue(False)
        yield from wait_scene("hiding the plane")
        ok = yield ("until", lambda: TRANSLATE_X not in handles(), POLL_TIMEOUT_S)
        check(ok, "Show Projection Plane off takes the handle away (%r)" % (sorted(handles()),))
        show.setValue(True)
        yield from wait_scene("showing the plane again")
        # With no handle to draw the view leaves the node handle tool, so it is picked again.
        ok = yield ("until", lambda: node_handle.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Show Projection Plane on enables the node handle tool again")
        if tool() != "nodeHandle":
            node_handle.click()
        yield settle()
        check(tool() == "nodeHandle", "the node handle tool is picked again (got %r)" % (tool(),))
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "Show Projection Plane on brings the handle back")
        generate.setValue(BY_DENSITY)
        yield from wait_scene("going back to By Density")
        ok = yield ("until", lambda: TRANSLATE_X not in handles(), POLL_TIMEOUT_S)
        check(ok, "By Density takes the handle away (%r)" % (sorted(handles()),))

        gt.close_all_panels()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
