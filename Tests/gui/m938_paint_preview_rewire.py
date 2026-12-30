"""With GeoTexturePaint's panel open, the viewer's paint preview follows rewiring upstream of the
viewed node, without the panel being raised again and without the viewer's or the paint node's
inputs changing.

Graph: GeoPrimitive grid -> GeoKernel (Cd yellow) -> GeoUVFlatten, which feeds GeoTexturePaint's
Geometry input and input 0 of a GeoMerge; a blue Constant on GeoTexturePaint's Base; a second grid
moved far off screen by a GeoTransform on the GeoMerge's input 1; the Viewer on the GeoMerge, in the
top view framed on the first grid. Only the GeoMerge's input 0 is rewired.

  - The grid shows yellow. With input 0 on the second grid, the panel is opened, so the preview is
    requested while it does not apply.
  - Input 0 back on GeoUVFlatten: the grid shows the blue texture.
  - Input 0 on the second grid: no blue is left on screen.
  - Input 0 on GeoUVFlatten again: the grid is blue again.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT, one PNG per screenshot. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
GRID = 1
GRID_SIZE = 2.
GRID_DIVISIONS = 8
TILE_1K = 0
CD_SNIPPET = "@Cd = {1, 1, 0};"
OFF_SCREEN = (1000., 0., 1000.)
SAMPLE_STEP = 6
MIN_GRID_SAMPLES = 200
MIN_SHARE = 0.6

try:
    import NatronEngine

    from PySide6.QtCore import QMetaObject, QPoint, Qt
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(GRID)
    grid.getParam("gridSize").set(GRID_SIZE, GRID_SIZE)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)
    kernel = make("GeoKernel")
    kernel.getParam("snippet").setValue(CD_SNIPPET)
    flatten = make("GeoUVFlatten")
    paint = make("GeoTexturePaint")
    paint.getParam("tileResolution").setValue(TILE_1K)
    constant = make("Constant")
    constant.getParam("color").set(0., 0., 1., 1.)
    far_grid = make("GeoPrimitive")
    far_grid.getParam("type").setValue(GRID)
    far_move = make("GeoTransform")
    far_move.getParam("translate").set(*OFF_SCREEN)
    merge = make("GeoMerge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((grid, kernel, flatten, paint)):
        node.setPosition(0, 100 * i)
    constant.setPosition(250, 300)
    far_grid.setPosition(-250, 0)
    far_move.setPosition(-250, 100)
    merge.setPosition(-100, 400)
    viewer.setPosition(-100, 500)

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
        return view() is not None and bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) \
            and not prop("natronSceneError")

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(widget, k, modifiers=Qt.NoModifier):
        """A key press on widget, after making its window active: an inactive window drops shortcuts."""
        widget.activateWindow()
        widget.setFocus()
        QApplication.processEvents()
        QTest.keyClick(widget, k, modifiers)
        QApplication.processEvents()

    def top_view():
        """Puts the 3D view in the top view, frames everything and hides the ground grid, whose blue
        axis line would be sampled as texture."""
        v = view()
        if v is None:
            return False
        key(v, Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(view(), Qt.Key_A)
        if prop("natronSceneShowGrid") is True:
            key(view(), Qt.Key_G, Qt.ControlModifier)
            hidden = yield ("until", lambda: prop("natronSceneShowGrid") is False, POLL_TIMEOUT_S)
            ok = ok and hidden
        yield settle()
        return ok

    def classify(r, g, b):
        """The colour a pixel shows, by which channels dominate, so shading does not matter."""
        if max(r, g, b) < 60:
            return None
        if b > 2 * r and b > 2 * g:
            return "blue"
        if r > 2 * b and g > 2 * b and min(r, g) > 0.7 * max(r, g):
            return "yellow"
        return None

    class Colours(object):
        """Classified samples of the view's area, read from a screen grab: a widget grab of a GL view
        can come out blank under llvmpipe."""

        def __init__(self, widget):
            origin = widget.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(),
                                                                widget.height()).toImage()
            image = image.convertToFormat(QImage.Format_RGBA8888)
            data = bytes(image.constBits())[:image.sizeInBytes()]
            stride = image.bytesPerLine()
            self.samples = {}
            for y in range(0, image.height(), SAMPLE_STEP):
                for x in range(0, image.width(), SAMPLE_STEP):
                    i = y * stride + 4 * x
                    self.samples[(x, y)] = classify(data[i], data[i + 1], data[i + 2])

        def count(self, name):
            return sum(1 for c in self.samples.values() if c == name)

        def counts(self):
            return dict((name, self.count(name)) for name in ("yellow", "blue"))

    def view_colours():
        v = view()
        return Colours(v) if v is not None else None

    def blue_share(points):
        colours = view_colours()
        if colours is None or not points:
            return 0.
        return sum(1 for p in points if colours.samples.get(p) == "blue") / float(len(points))

    def no_blue():
        colours = view_colours()
        return colours is not None and colours.count("blue") == 0

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def rewire_merge(node, label):
        merge.disconnectInput(0)
        require(merge.connectInput(0, node), label)

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(kernel.connectInput(0, grid), "connect the GeoKernel to the grid")
        require(flatten.connectInput(0, kernel), "connect GeoUVFlatten to the GeoKernel")
        require(paint.connectInput(0, flatten), "connect GeoTexturePaint's Geometry input to GeoUVFlatten")
        require(paint.connectInput(1, constant), "connect the blue Constant to GeoTexturePaint's Base input")
        require(far_move.connectInput(0, far_grid), "connect the GeoTransform to the second grid")
        require(merge.connectInput(0, flatten), "connect GeoUVFlatten to the GeoMerge's input 0")
        require(viewer.connectInput(0, merge), "connect the Viewer to the GeoMerge")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        for node in (kernel, flatten, merge):
            message = node.getPersistentMessage()
            check(not message, "%s reports no error (%r)" % (node.getPluginID(), message))
        ok = yield from top_view()
        check(ok, "the view is in the top view, its ground grid hidden")
        # Framed before the second grid joins, so that it lies off screen.
        require(merge.connectInput(1, far_move), "connect the moved second grid to the GeoMerge's input 1")

        section("base look")
        ok = yield ("until", lambda: view_colours().count("yellow") >= MIN_GRID_SAMPLES, POLL_TIMEOUT_S)
        yield settle()
        colours = view_colours()
        report("NOTE samples unbound %r" % (colours.counts(),))
        require(ok and colours.count("blue") == 0, "the grid shows its yellow Cd, untextured (%r)" % (colours.counts(),))
        grid_points = [p for p, c in colours.samples.items() if c == "yellow"]
        shot("m938-base-look.png")

        section("requested while not applying")
        rewire_merge(far_move, "connect the GeoMerge's input 0 to the second grid")
        ok = yield ("until", lambda: view_colours().count("yellow") == 0, POLL_TIMEOUT_S)
        check(ok, "with input 0 on the second grid, the first grid leaves the view (%r)" % (view_colours().counts(),))
        open_panel(paint)
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open GeoTexturePaint's settings panel, which requests its preview in the viewer")
        yield settle()
        check(no_blue(), "no blue shows while the paint node's geometry is not viewed (%r)" % (view_colours().counts(),))
        shot("m938-requested-unviewed.png")

        section("rewired onto the painted geometry")
        rewire_merge(flatten, "connect the GeoMerge's input 0 back to GeoUVFlatten")
        ok = yield ("until", lambda: blue_share(grid_points) >= MIN_SHARE, POLL_TIMEOUT_S)
        yield settle()
        report("NOTE samples bound %r" % (view_colours().counts(),))
        check(ok, "the grid shows the blue texture once it is viewed again (%.2f of %d samples)"
              % (blue_share(grid_points), len(grid_points)))
        shot("m938-bound.png")

        section("rewired away")
        rewire_merge(far_move, "connect the GeoMerge's input 0 to the second grid again")
        ok = yield ("until", no_blue, POLL_TIMEOUT_S)
        yield settle()
        report("NOTE samples rewired away %r" % (view_colours().counts(),))
        check(ok, "no blue is left once the painted geometry is no longer viewed (%r)" % (view_colours().counts(),))
        shot("m938-rewired-away.png")

        section("rewired back")
        rewire_merge(flatten, "connect the GeoMerge's input 0 to GeoUVFlatten again")
        ok = yield ("until", lambda: blue_share(grid_points) >= MIN_SHARE, POLL_TIMEOUT_S)
        yield settle()
        report("NOTE samples rewired back %r" % (view_colours().counts(),))
        check(ok, "the grid is blue again (%.2f of %d samples)" % (blue_share(grid_points), len(grid_points)))
        check(panel_of(paint) is not None, "GeoTexturePaint's panel stayed open throughout")
        shot("m938-rewired-back.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
