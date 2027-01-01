"""The four geometry mask nodes show their mask in the viewer while their settings panel is open.

Graph: GeoPrimitive (grid) -> GeoMountain -> GeoMaskBuilder -> GeoMaskByFeature -> GeoMaskByCurve
(Curves: a closed GeoCurve square) -> GeoMaskByGeometry (Geometry to Mask By: a GeoPrimitive
sphere) -> Viewer1. Each mask node is set up so its mask holds values between 0 and 1 on the
hilly grid, which the false-colour ramp draws in saturated purples, reds and oranges; the grid's
own look is grey.

Checks, for each mask node in turn with the viewer on it:
  - with every panel closed the view shows the grid's normal, unsaturated look;
  - with the node's settings panel open the view shows the false-colour ramp (many saturated
    pixels), and a captioned screenshot is saved;
  - with the panel closed again the view returns to the normal look.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
GRID = 1
SPHERE = 3
GRID_DIVISIONS = 60
PIXEL_STEP = 4
# A channel spread above this is a saturated pixel; the grid's grey shading stays well below it.
SATURATION = 60
# The false-colour ramp covers much of the view; a few axis or handle pixels never reach this.
MIN_FALSE_COLOUR_PIXELS = 400

try:
    from PySide6.QtCore import QMetaObject, QPoint
    from PySide6.QtGui import QGuiApplication

    import guitest
    from guitest import check, close_all_panels, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    def connect(node, index, source):
        require(node.connectInput(index, source), "connect %s input %d to %s" % (node.getScriptName(), index, source.getScriptName()))

    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(GRID)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)

    mountain = make("GeoMountain")
    connect(mountain, 0, grid)
    mountain.getParam("height").setValue(0.3)

    builder = make("GeoMaskBuilder")
    connect(builder, 0, mountain)
    builder.getParam("scale").set(0.3, 0.3, 0.3)

    feature = make("GeoMaskByFeature")
    connect(feature, 0, builder)
    feature.getParam("enableSlope").setValue(False)
    feature.getParam("enableAltitude").setValue(True)
    feature.getParam("altitudeInputMin").setValue(-0.15)
    feature.getParam("altitudeInputMax").setValue(0.15)

    curve = make("GeoCurve")
    curve.getParam("coordinates").setValue("-0.2,0,-0.2 0.2,0,-0.2 0.2,0,0.2 -0.2,0,0.2")
    curve.getParam("close").setValue(True)
    by_curve = make("GeoMaskByCurve")
    connect(by_curve, 0, feature)
    connect(by_curve, 1, curve)
    by_curve.getParam("radius").setValue(0.25)

    sphere = make("GeoPrimitive")
    sphere.getParam("type").setValue(SPHERE)
    sphere.getParam("sphereRadius").setValue(0.15)
    by_geometry = make("GeoMaskByGeometry")
    connect(by_geometry, 0, by_curve)
    connect(by_geometry, 1, sphere)
    by_geometry.getParam("radius").setValue(0.3)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")

    for i, node in enumerate([grid, mountain, builder, feature, by_curve, by_geometry, viewer]):
        node.setPosition(0, 100 * i)
    curve.setPosition(200, 400)
    sphere.setPosition(200, 500)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(k):
        from PySide6.QtTest import QTest
        from PySide6.QtWidgets import QApplication
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def saturated_pixels():
        v = view()
        if v is None:
            return 0
        image = v.grab().toImage()
        if image.isNull():
            origin = v.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        count = 0
        for y in range(0, image.height(), PIXEL_STEP):
            for x in range(0, image.width(), PIXEL_STEP):
                c = image.pixelColor(x, y)
                channels = (c.red(), c.green(), c.blue())
                if max(channels) - min(channels) > SATURATION:
                    count += 1
        return count

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def view_node(node):
        viewer.disconnectInput(0)
        connect(viewer, 0, node)

    def node_section(node, label):
        name = node.getScriptName()
        section(name)
        close_all_panels()
        view_node(node)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view shows %s (%r)" % (name, prop("natronSceneError")))
        yield settle()
        yield ("until", lambda: not guitest.any_panel_open(), POLL_TIMEOUT_S)
        yield settle()
        baseline = saturated_pixels()
        report("NOTE %s with no panel open: %d saturated pixels" % (name, baseline))
        check(baseline < MIN_FALSE_COLOUR_PIXELS, "%s with no panel open shows the grid's normal look (%d saturated pixels)" % (name, baseline))

        open_panel(node)
        ok = yield ("until", lambda: saturated_pixels() >= max(MIN_FALSE_COLOUR_PIXELS, 4 * baseline), POLL_TIMEOUT_S)
        shown = saturated_pixels()
        check(ok, "%s with its panel open shows the false-colour mask (%d saturated pixels)" % (name, shown))
        shot("m1113-%s-mask.png" % label)
        report("CAPTION m1113-%s-mask.png: %s with its settings panel open; the grid shows its mask as a false-colour ramp" % (label, name))

        close_all_panels()
        ok = yield ("until", lambda: not guitest.any_panel_open() and saturated_pixels() <= baseline + MIN_FALSE_COLOUR_PIXELS // 4,
                    POLL_TIMEOUT_S)
        check(ok, "%s with its panel closed shows the normal look again (%d saturated pixels)" % (name, saturated_pixels()))

    def steps():
        from PySide6.QtCore import Qt
        close_all_panels()
        connect(viewer, 0, by_geometry)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

        for node, label in [(builder, "builder"), (feature, "feature"), (by_curve, "curve"), (by_geometry, "geometry")]:
            yield from node_section(node, label)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
