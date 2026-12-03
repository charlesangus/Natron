"""EdgePush at 1920x1080: a soft-alpha Rectangle source, a second Rectangle on the Matte input and a
Viewer. The script cycles every Matte option, Erode +3 and -3, Softness 0 and 0.2, both Fill Extent
options and the Edge Mask Layer set to a new layer, checking after each change that the viewer
renders and the node reports no error. The properties panel, opened at its natural size, must fit
without a scrollbar, with every knob label on screen. Screenshots go to
$NATRON_GUI_TEST_OUT/shots/, one file each: edgepush_panel.png, and the viewer for the default,
matte_alpha, erode_pos, erode_neg, softness, format_extent and edge_mask states as
edgepush_viewer_<state>.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m238_edgepush.py <Natron.AppImage>
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
MATTE_INPUT = 2
MATTE_OPTIONS = (
    "none", "sourceAlpha", "sourceInvertedAlpha", "matteLuminance", "matteInvertedLuminance",
    "matteAlpha", "matteInvertedAlpha",
)
EXTENT_OPTIONS = ("sourceRoD", "sourceRoDAndFormat")
KNOB_LABELS = (
    "Matte", "Source Premultiplied", "Threshold", "Softness", "Erode", "Fill Extent",
    "Edge Mask Layer", "Premultiply Output",
)
MASK_LAYER_ID = "edge"
MASK_LAYER_CHANNELS = ["mask"]

try:
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QScrollArea

    import guitest as gt
    from guitest import check, report, require

    SHOT_DIR = os.path.join(gt.OUT, "shots")
    os.makedirs(SHOT_DIR, exist_ok=True)

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def label_widgets(panel, text):
        found = []
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.text().strip().rstrip(":") == text:
                    found.append(w)
            except RuntimeError:
                continue
        return found

    def crop(name, widget):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(widget.mapToGlobal(widget.rect().topLeft()), widget.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(SHOT_DIR, name + ".png")
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            check(False, "save screenshot " + path)

    def viewer_widget():
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return visible[0] if visible else None

    def shape(name, x, softness):
        node = app.createNode("Rectangle")
        require(node is not None, "create " + name, gt.plugin_problem("Rectangle"))
        node.setPosition(x, 0)
        soft = node.getParam("softness")
        if soft is not None:
            soft.setValue(softness)
        return node

    def panel_fits(panel):
        height = QGuiApplication.primaryScreen().geometry().height()
        for area in panel.findChildren(QScrollArea):
            bar = area.verticalScrollBar()
            check(bar.maximum() == 0, "the EdgePush panel needs no scrolling (range %d)" % bar.maximum())
        for text in KNOB_LABELS:
            found = label_widgets(panel, text)
            check(bool(found), "the panel shows the %s label" % text)
            for w in found:
                bottom = w.mapToGlobal(w.rect().bottomLeft()).y()
                check(0 <= bottom < height, "the %s label is on screen, bottom at %d" % (text, bottom))

    def steps():
        gt.section("edgepush")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        gt.close_all_panels()
        screen = QGuiApplication.primaryScreen().geometry()
        check((screen.width(), screen.height()) == (1920, 1080), "the screen is 1920x1080, got %dx%d" % (screen.width(), screen.height()))

        source = shape("the source Rectangle", -200, 0.3)
        matte = shape("the matte Rectangle", 200, 0.1)
        node = app.createNode("EdgePush")
        require(node is not None, "create EdgePush", gt.plugin_problem("EdgePush"))
        node.setPosition(0, 150)
        require(node.connectInput(0, source), "connect the source to EdgePush")
        require(node.connectInput(MATTE_INPUT, matte), "connect the matte to EdgePush's Matte input")
        viewer = app.createNode("Viewer")
        require(viewer is not None, "create a Viewer", gt.plugin_problem("Viewer"))
        require(viewer.connectInput(0, node), "connect the Viewer to EdgePush")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is on screen")

        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open EdgePush's settings panel")
        yield ("sleep", 800)
        panel = panel_of(node)
        panel_fits(panel)
        crop("edgepush_panel", panel)

        matte_knob = node.getParam("matte")
        erode = node.getParam("erode")
        softness = node.getParam("softness")
        extent = node.getParam("fillExtent")
        mask_layer = node.getParam("edgeMaskLayer")
        require(None not in (matte_knob, erode, softness, extent, mask_layer), "EdgePush has its matte, erode, softness, fillExtent and edgeMaskLayer knobs")
        check(tuple(matte_knob.getOptions()) == MATTE_OPTIONS, "Matte offers its seven options in order, got %r" % (matte_knob.getOptions(),))
        check(tuple(extent.getOptions()) == EXTENT_OPTIONS, "Fill Extent offers two options, got %r" % (extent.getOptions(),))

        def viewer_shot(state):
            crop("edgepush_viewer_" + state, viewer_widget())

        def state_ok(label):
            check(not gt.viewer_messages(), "%s: the viewer shows no message, got %r" % (label, gt.viewer_messages()))
            check(gt.viewer_centre_colour() is not None, "%s: the viewer is up" % label)

        yield ("sleep", SETTLE_MS)
        state_ok("default")
        viewer_shot("default")

        for option in MATTE_OPTIONS:
            matte_knob.set(option)
            yield ("sleep", SETTLE_MS)
            state_ok("Matte " + option)
            if option == "matteAlpha":
                viewer_shot("matte_alpha")
        matte_knob.set("sourceAlpha")

        for value, state in ((3., "erode_pos"), (-3., "erode_neg")):
            erode.setValue(value)
            yield ("sleep", SETTLE_MS)
            state_ok("Erode %g" % value)
            viewer_shot(state)
        erode.setValue(0.)

        for value in (0., 0.2):
            softness.setValue(value)
            yield ("sleep", SETTLE_MS)
            state_ok("Softness %g" % value)
        viewer_shot("softness")
        softness.setValue(0.)

        for option in EXTENT_OPTIONS:
            extent.set(option)
            yield ("sleep", SETTLE_MS)
            state_ok("Fill Extent " + option)
        viewer_shot("format_extent")
        extent.set("sourceRoD")

        require(app.addProjectLayer(MASK_LAYER_ID, MASK_LAYER_CHANNELS) is not None, "add the project layer %s.%s" % (MASK_LAYER_ID, MASK_LAYER_CHANNELS[0]))
        mask_layer.setLayer(MASK_LAYER_ID)
        yield ("sleep", SETTLE_MS)
        check(mask_layer.getLayer() == MASK_LAYER_ID, "Edge Mask Layer holds %s, got %r" % (MASK_LAYER_ID, mask_layer.getLayer()))
        state_ok("Edge Mask Layer")
        viewer_shot("edge_mask")
        panel_fits(panel_of(node))


    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
