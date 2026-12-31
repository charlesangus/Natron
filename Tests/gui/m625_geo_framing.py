"""Framing native geometry in the 3D view: A frames everything shown and F the selected prim, both
from the geometry the view serves rather than from stage prims, which a geometry view has none of
with extent.

Graph: GeoPrimitive Cube (cube) -> GeoTransform Xform (translated off the origin), then
GeoScatter Scatter on the Xform. The expected framing is computed from natronGeoBounds (the points
on screen): the camera pivot at their centre and the distance radius / sin(fovY / 2) * 1.05, read
back from natronSceneFreeCamera (pivot x, y, z, distance, azimuth, elevation, fovY).
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DEFAULT_NAVIGATION_PRESET = 0
CUBE = 2
COUNT = 200
PSCALE = 0.05
TOL = 1e-3

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    xform = make("GeoTransform", "Xform", 0, 120)
    require(xform.connectInput(0, cube), "connect Cube into Xform")
    xform.getParam("translate").set(3.0, 1.0, 0.0)
    scatter = make("GeoScatter", "Scatter", 200, 120)
    scatter.getParam("generate").setValue(0)
    scatter.getParam("totalCount").setValue(COUNT)
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("useOutputRadiusAttribute").setValue(True)
    scatter.getParam("scaleRadiiBy").setValue(1000.0)
    scatter.getParam("useMaxRelaxRadius").setValue(True)
    scatter.getParam("maxRelaxRadius").setValue(PSCALE)
    require(scatter.connectInput(0, xform), "connect Xform into Scatter")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def shown_points():
        return int(prop("natronGeoShownPoints") or 0)

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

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

    def bounds():
        value = prop("natronGeoBounds")
        return [float(x) for x in value] if value and len(value) == 6 else None

    def camera():
        value = prop("natronSceneFreeCamera")
        return [float(x) for x in value] if value and len(value) == 7 else None

    def selection():
        value = prop("natronSceneSelection")
        return [str(p) for p in value] if value else []

    def expected(b, c):
        """The pivot and distance framing b gives with the field of view of camera c."""
        centre = [(b[i] + b[i + 3]) * 0.5 for i in range(3)]
        radius = 0.5 * math.sqrt(sum((b[i + 3] - b[i]) ** 2 for i in range(3)))
        return centre, radius / math.sin(math.radians(c[6]) * 0.5) * 1.05

    def framed_on(b):
        c = camera()
        if b is None or c is None:
            return False
        centre, distance = expected(b, c)
        return all(abs(c[i] - centre[i]) < TOL for i in range(3)) and abs(c[3] - distance) < TOL * max(1.0, distance)

    def describe(b):
        c = camera()
        want = expected(b, c) if b is not None and c is not None else None
        return "camera %r, bounds %r, expected %r" % (c, b, want)

    def wait_bounds(test, what):
        v = view()
        v.update()
        ok = yield ("until", lambda: scene_drawn() and bounds() is not None and test(bounds()), POLL_TIMEOUT_S)
        require(ok, "the view shows %s (%r, %r)" % (what, prop("natronGeoBounds"), prop("natronSceneError")))
        yield settle()

    def frame(k, b, what):
        key(k)
        ok = yield ("until", lambda: framed_on(b), POLL_TIMEOUT_S)
        check(ok, "%s frames %s: %s" % ("A" if k == Qt.Key_A else "F", what, describe(b)))
        yield settle()
        return ok

    def steps():
        require(viewer.connectInput(0, xform), "connect the Viewer to Xform")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        view().setProperty("natronGeoPublishBounds", True)
        yield from wait_bounds(lambda b: b[0] > 2.0, "the translated cube")

        section("A frames the whole cube off the origin")
        cube_bounds = bounds()
        yield from frame(Qt.Key_A, cube_bounds, "the translated cube")
        shot("m625-frame-all-cube.png")

        section("F frames the selected native prim")
        pick_tool("sceneToolSelect", "Select")
        pick_tool("geoPickObjects", "Objects")
        yield settle()
        v = view()
        click(QPointF(v.width() * 0.5, v.height() * 0.5))
        ok = yield ("until", lambda: len(selection()) > 0, POLL_TIMEOUT_S)
        require(ok, "a click on the cube selects it (%r)" % (prop("natronSceneSelection"),))
        report("NOTE selection %r" % (selection(),))
        xform.getParam("translate").set(-2.0, 0.5, 1.0)
        yield from wait_bounds(lambda b: b[0] < -2.0, "the moved cube")
        check(len(selection()) > 0, "the cube stays selected after it moves (%r)" % (selection(),))
        moved = bounds()
        yield from frame(Qt.Key_F, moved, "the selected cube where it moved to")
        shot("m625-frame-selected-cube.png")

        section("A frames scattered points")
        cube_points = shown_points()
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, scatter), "connect the Viewer to Scatter")
        ok = yield ("until", lambda: scene_drawn() and bounds() is not None
                    and (shown_points() == COUNT or shown_points() != cube_points), POLL_TIMEOUT_S)
        require(ok, "the view shows the scattered points (%r shown, cube %r, %r)"
                % (prop("natronGeoShownPoints"), cube_points, prop("natronSceneError")))
        yield settle()
        yield from frame(Qt.Key_A, bounds(), "the scattered points")
        shot("m625-frame-all-scatter.png")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
