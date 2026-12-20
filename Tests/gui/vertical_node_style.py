"""Geometry nodes are drawn in the vertical style.

Checks that GeoTransform and GeoMerge get the vertical item, that GeoMerge's body widens as
inputs are connected, and that hovering a connector names it. Shots each node plain, GeoMerge
with an attribute-conflict warning and GeoWrangle with a compile error, one file each.
"""

import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 600
SHOT_ZOOM = 2.0
MERGE_INPUTS = 10
DEFAULT_BODY_WIDTH = 80.0

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, node_error, plugin_problem, report, require, run, section, viewer_up, widgets_of

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def tagged(role, node):
        """The graph items whose data(0) is role and data(1) is node's name."""
        view = graph_view()
        if view is None:
            return []
        name = node.getScriptName()
        found = []
        try:
            items = list(view.items())
        except RuntimeError:
            return []
        for item in items:
            try:
                if str(item.data(0)) == role and str(item.data(1)) == name:
                    found.append(hold(item))
            except RuntimeError:
                continue
        return found

    def node_box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def view_on(node, zoom):
        view = graph_view()
        view.resetTransform()
        view.scale(zoom, zoom)
        x, y, w, h = node_box(node)
        view.centerOn(x + w / 2.0, y + h / 2.0)
        view.viewport().update()
        QApplication.processEvents()

    def hover(scene_pos):
        view = graph_view()
        pos = view.mapFromScene(scene_pos)
        QApplication.sendEvent(view.viewport(), QMouseEvent(QEvent.MouseMove, QPointF(pos), Qt.NoButton, Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def shown_connector_name(node):
        for item in tagged("verticalConnectorName", node):
            if item.isVisible():
                return str(item.text())
        return ""

    def save_crop(node, name):
        QApplication.processEvents()
        view = graph_view()
        vp = view.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        x, y, w, h = node_box(node)
        tl = view.mapFromScene(QPointF(x - 0.5 * w, y - 1.5 * h))
        br = view.mapFromScene(QPointF(x + 3.5 * w, y + 3.0 * h))
        crop = pix.copy(min(tl.x(), br.x()), min(tl.y(), br.y()), abs(br.x() - tl.x()), abs(br.y() - tl.y()))
        if crop.isNull():
            crop = pix
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if crop.save(path) else "NOTE could not save ") + path)

    def show_on_viewer(viewer, node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "the Viewer shows " + node.getScriptName())

    def steps():
        ok = yield ("until", lambda: bool(widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")

        section("setup")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 600)
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is visible")
        transform = make("GeoTransform", 0, 0)
        merge = make("GeoMerge", 400, 0)
        read = make("Read", 800, 0)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)

        section("item type")
        check(len(tagged("verticalNode", transform)) == 1, "GeoTransform is drawn in the vertical style")
        check(len(tagged("verticalNode", merge)) == 1, "GeoMerge is drawn in the vertical style")
        check(len(tagged("verticalNode", read)) == 0, "a Read keeps the classic style")
        check(len(tagged("verticalConnectorName", transform)) == 1, "GeoTransform has a connector name item")

        section("plain shots")
        view_on(transform, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(transform, "vertical_geotransform.png")
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_geomerge.png")

        section("hover")
        view_on(transform, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        x, y, w, h = node_box(transform)
        hover(QPointF(x + w / 2.0, y))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(transform)
        check(got == "Source", "hovering GeoTransform's input names it Source (got %r)" % got)
        hover(QPointF(x + w / 2.0, y + h))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(transform)
        check(got == "Output", "hovering GeoTransform's output names it Output (got %r)" % got)
        save_crop(transform, "vertical_geotransform_hover.png")
        hover(QPointF(x - 4.0 * w, y - 4.0 * h))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(transform)
        check(got == "", "moving away hides the connector name (got %r)" % got)

        section("width")
        start_width = node_box(merge)[2]
        check(abs(start_width - DEFAULT_BODY_WIDTH) < 1.0, "an unconnected GeoMerge keeps the default width (%g)" % start_width)
        sources = []
        for i in range(MERGE_INPUTS):
            source = make("GeoPrimitive", 300 + 60 * i, -250)
            require(merge.connectInput(i, source), "connect GeoMerge input %d" % i)
            sources.append(source)
        yield ("sleep", SETTLE_MS)
        wide_width = node_box(merge)[2]
        check(wide_width > start_width + 1.0, "GeoMerge widens with %d inputs (%g -> %g)" % (MERGE_INPUTS, start_width, wide_width))
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        x, y, w, h = node_box(merge)
        slots = MERGE_INPUTS + 1
        hover(QPointF(x + w * 0.5 / slots, y))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(merge)
        check(got == "0", "hovering GeoMerge's first input names it 0 (got %r)" % got)
        save_crop(merge, "vertical_geomerge_wide.png")
        for i in range(MERGE_INPUTS):
            merge.disconnectInput(i)
        hover(QPointF(x - 4.0 * w, y - 4.0 * h))
        yield ("sleep", SETTLE_MS)

        section("warning")
        tag_a = make("GeoWrangle", 300, -120)
        tag_b = make("GeoWrangle", 360, -120)
        require(tag_a.connectInput(0, sources[0]), "connect the first tagging GeoWrangle")
        require(tag_b.connectInput(0, sources[1]), "connect the second tagging GeoWrangle")
        tag_a.getParam("snippet").setValue('s@tag = "a";')
        tag_b.getParam("snippet").setValue("f@tag = 1;")
        require(merge.connectInput(0, tag_a), "merge the string tag")
        require(merge.connectInput(1, tag_b), "merge the float tag")
        show_on_viewer(viewer, merge)
        ok = yield ("until", lambda: bool(node_error(merge)), POLL_TIMEOUT_S)
        check(ok, "GeoMerge warns about the conflicting tag attribute (got %r)" % node_error(merge))
        yield ("sleep", SETTLE_MS)
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_geomerge_warning.png")

        section("error")
        wrangle = make("GeoWrangle", 800, 300)
        require(wrangle.connectInput(0, sources[2]), "connect the broken GeoWrangle")
        wrangle.getParam("snippet").setValue("this is not a snippet")
        show_on_viewer(viewer, wrangle)
        ok = yield ("until", lambda: bool(node_error(wrangle)), POLL_TIMEOUT_S)
        check(ok, "GeoWrangle reports its compile error (got %r)" % node_error(wrangle))
        yield ("sleep", SETTLE_MS)
        view_on(wrangle, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(wrangle, "vertical_geowrangle_error.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
