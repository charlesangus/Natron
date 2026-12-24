"""EdgeDistort at 1920x1080: a CheckerBoard keyed into the alpha of a soft Rectangle as the source (so the
distorted checker squares show where the edge is pulled outwards), a smaller Radial on the Matte input, a Constant
for the Vector input and a Viewer. The script cycles every Matte option, Erode +3 and -3, Softness 0 and 0.2, Amount
0, 30 and back to 10, Blur 2 and 40, the Filter through Cubic, Impulse, Keys (with Clamp), Sinc (with Lobes 2) and
Bicubic (with B 0 and C 0.75), the Vector input connected and disconnected, and the Edge Mask Layer, edge.mask by default,
set to None, checking after each change that the viewer renders and the node reports no error. The properties panel,
opened at its natural size, must fit without a scrollbar, with every knob label the filter shows on screen.
Screenshots go to $NATRON_GUI_TEST_OUT/shots/, one file each: edgedistort_panel.png, edgedistort_panel_sinc.png and
edgedistort_panel_bicubic.png, and the viewer for the default, matte_alpha, erode_pos, erode_neg, softness,
amount_zero, amount_large, blur_small, blur_large, filter_impulse, filter_keys_clamp, filter_sinc, filter_bicubic,
vector and no_mask states as edgedistort_viewer_<state>.png. For matte_alpha the viewer is also pointed at the
source alone and at the matte's alpha alone, saved as edgedistort_viewer_matte_alpha_source.png and
edgedistort_viewer_matte_alpha_matte.png, so that the result can be judged against its inputs.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m594_edgedistort.py <Natron.AppImage>
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 120.0
NO_RENDER_GRACE_S = 4.0
STABLE_S = 1.0
GRAB_INTERVAL_S = 0.3
BOX_SIZE = 60.0
MATTE_SEMI_AXES = (270.0, 150.0)
BOX_COLOURS = (
    (0.9, 0.1, 0.1, 1.0), (0.1, 0.8, 0.2, 1.0), (0.1, 0.2, 0.9, 1.0), (0.95, 0.85, 0.1, 1.0),
)
MATTE_INPUT = 2
VECTOR_INPUT = 3
VECTOR_COLOUR = (0.7, -0.4, 0.0, 1.0)
CHANNELS_RGB = 1
CHANNELS_ALPHA = 5
MATTE_OPTIONS = (
    "none", "sourceAlpha", "sourceInvertedAlpha", "matteLuminance", "matteInvertedLuminance",
    "matteAlpha", "matteInvertedAlpha",
)
KNOB_LABELS = (
    "Matte", "Source Premultiplied", "Threshold", "Softness", "Erode", "Amount", "Blur", "Filter",
    "Edge Mask Layer", "Premultiply Output",
)
# The filter's own knobs, which the panel shows for the filters that read them.
FILTER_STATES = (
    ("impulse", "filter_impulse", ()),
    ("keys", "filter_keys_clamp", ("Clamp",)),
    ("sinc", "filter_sinc", ("Lobes",)),
    ("bicubic", "filter_bicubic", ("Bicubic B", "Bicubic C")),
)
MASK_LAYER_ID = "edge"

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

    def make_node(plugin, name, x, y):
        node = app.createNode(plugin)
        require(node is not None, "create " + name, gt.plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def set_pair(node, name, x, y):
        knob = node.getParam(name)
        require(knob is not None, "%s has a %s knob" % (node.getLabel(), name))
        knob.set(x, y)

    def frame_size():
        probe = make_node("CheckerBoard", "the size probe", -600, 0)
        w, h = 1920.0, 1080.0
        try:
            rod = probe.getRegionOfDefinition(1, 0)
            if rod.x2 - rod.x1 > 0 and rod.y2 - rod.y1 > 0:
                w, h = rod.x2 - rod.x1, rod.y2 - rod.y1
        except Exception:
            report("NOTE no region of definition from the probe; assuming 1920x1080")
        probe.destroy(False)
        return w, h

    def boxed_shape(plugin, name, x, y, frame, fraction, softness):
        """A centred shape, opaque white inside and alpha 0 outside. fraction is a share of the frame, or a
        (semi-axis x, semi-axis y) tuple in pixels."""
        node = make_node(plugin, name, x, y)
        extent = node.getParam("extent")
        require(extent is not None, name + " has an extent knob")
        options = [str(o).lower().replace(" ", "") for o in extent.getOptions()]
        require("size" in options, "%s's extent menu has a Size entry (%r)" % (name, options))
        extent.setValue(options.index("size"))
        w, h = frame
        width, height = (2 * fraction[0], 2 * fraction[1]) if isinstance(fraction, tuple) else (w * fraction, h * fraction)
        set_pair(node, "bottomLeft", (w - width) / 2, (h - height) / 2)
        set_pair(node, "size", width, height)
        node.getParam("color0").set(0.0, 0.0, 0.0, 0.0)
        node.getParam("color1").set(1.0, 1.0, 1.0, 1.0)
        node.getParam("softness").setValue(softness)
        return node

    def make_source(frame):
        checker = make_node("CheckerBoard", "the source CheckerBoard", -300, -150)
        set_pair(checker, "boxSize", BOX_SIZE, BOX_SIZE)
        for index, rgba in enumerate(BOX_COLOURS):
            checker.getParam("color%d" % index).set(*rgba)
        for name in ("lineWidth", "centerlineWidth"):
            knob = checker.getParam(name)
            if knob is not None:
                knob.setValue(0.0)
        window = boxed_shape("Rectangle", "the source Rectangle", -100, -150, frame, 0.5, 60.0)
        keyed = make_node("Merge", "the Merge keying the checker into the Rectangle", -200, -50)
        operation = keyed.getParam("operation")
        require(operation is not None and "in" in list(operation.getOptions()), "Merge offers the in operation")
        operation.set("in")
        require(keyed.connectInput(0, window), "connect the Rectangle to the Merge's B input")
        require(keyed.connectInput(1, checker), "connect the CheckerBoard to the Merge's A input")
        return keyed

    def viewer_flag(name):
        widget = viewer_widget()
        return widget is not None and bool(widget.property(name))

    def stale_transitions():
        widget = viewer_widget()
        return int(widget.property("natronViewerStaleTransitions") or 0) if widget is not None else 0

    def grab_viewer():
        widget = viewer_widget()
        if widget is None:
            return None
        QApplication.processEvents()
        top_left = widget.mapToGlobal(widget.rect().topLeft())
        img = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return img.copy(top_left.x(), top_left.y(), widget.width(), widget.height())

    def render_finished(transitions_before, need_render):
        """True once a render requested after transitions_before has been displayed, the stale cue is gone
        and two grabs STABLE_S apart match. Without need_render, NO_RENDER_GRACE_S with no stale transition
        also counts, for a change that does not re-render."""
        state = {"start": time.time(), "last": None, "since": 0.0, "next": 0.0, "rendered": False}

        def predicate():
            now = time.time()
            if now < state["next"]:
                return False
            state["next"] = now + GRAB_INTERVAL_S
            state["rendered"] = state["rendered"] or stale_transitions() > transitions_before
            waiting = not state["rendered"] and (need_render or now - state["start"] < NO_RENDER_GRACE_S)
            if waiting or viewer_flag("natronViewerStale") or viewer_flag("natronStaleCueVisible"):
                state["last"] = None
                return False
            img = grab_viewer()
            if img is None:
                return False
            if state["last"] is not None and img == state["last"]:
                return now - state["since"] >= STABLE_S
            state["last"] = img
            state["since"] = now
            return False

        return predicate

    def frame_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible() and tab.metaObject().indexOfMethod("centerViewer()") >= 0:
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    QApplication.processEvents()
                    return
            except RuntimeError:
                continue
        report("NOTE could not frame the viewer: no centerViewer slot found")

    def panel_fits(panel, extra=()):
        height = QGuiApplication.primaryScreen().geometry().height()
        for area in panel.findChildren(QScrollArea):
            bar = area.verticalScrollBar()
            check(bar.maximum() == 0, "the EdgeDistort panel needs no scrolling (range %d)" % bar.maximum())
        for text in KNOB_LABELS + tuple(extra):
            found = label_widgets(panel, text)
            check(bool(found), "the panel shows the %s label" % text)
            for w in found:
                bottom = w.mapToGlobal(w.rect().bottomLeft()).y()
                check(0 <= bottom < height, "the %s label is on screen, bottom at %d" % (text, bottom))

    def steps():
        gt.section("edgedistort")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        gt.close_all_panels()
        screen = QGuiApplication.primaryScreen().geometry()
        check((screen.width(), screen.height()) == (1920, 1080), "the screen is 1920x1080, got %dx%d" % (screen.width(), screen.height()))

        frame = frame_size()
        source = make_source(frame)
        matte = boxed_shape("Radial", "the matte Radial", 200, 0, frame, MATTE_SEMI_AXES, 0.0)
        vector = make_node("Constant", "the Vector Constant", 400, 0)
        vector.getParam("color").set(*VECTOR_COLOUR)
        node = make_node("EdgeDistort", "EdgeDistort", 0, 150)
        require(node.connectInput(0, source), "connect the source to EdgeDistort")
        require(node.connectInput(MATTE_INPUT, matte), "connect the matte to EdgeDistort's Matte input")
        viewer = app.createNode("Viewer")
        require(viewer is not None, "create a Viewer", gt.plugin_problem("Viewer"))
        require(viewer.connectInput(0, node), "connect the Viewer to EdgeDistort")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is on screen")
        frame_viewer()

        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open EdgeDistort's settings panel")
        yield ("sleep", 800)
        panel = panel_of(node)
        panel_fits(panel)
        crop("edgedistort_panel", panel)

        matte_knob = node.getParam("matte")
        erode = node.getParam("erode")
        softness = node.getParam("softness")
        amount = node.getParam("amount")
        blur = node.getParam("blur")
        mask_layer = node.getParam("edgeMaskLayer")
        filter_knob = node.getParam("filter")
        clamp = node.getParam("clamp")
        lobes = node.getParam("lobes")
        bicubic_b = node.getParam("bicubicB")
        bicubic_c = node.getParam("bicubicC")
        require(None not in (matte_knob, erode, softness, amount, blur, filter_knob, clamp, lobes, bicubic_b, bicubic_c, mask_layer),
                "EdgeDistort has its matte, erode, softness, amount, blur, filter, clamp, lobes, bicubicB, bicubicC and edgeMaskLayer knobs")
        check(mask_layer.getLayer() == MASK_LAYER_ID, "Edge Mask Layer defaults to %s, got %r" % (MASK_LAYER_ID, mask_layer.getLayer()))
        check(app.getProjectLayer(MASK_LAYER_ID) is not None, "a fresh EdgeDistort adds the project layer %s" % MASK_LAYER_ID)
        filters = list(filter_knob.getOptions())
        check(filters[filter_knob.getValue()] == "cubic", "Filter defaults to cubic, got %r" % (filters[filter_knob.getValue()],))
        check(not clamp.getValue(), "Clamp defaults to off")
        check(tuple(matte_knob.getOptions()) == MATTE_OPTIONS, "Matte offers its seven options in order, got %r" % (matte_knob.getOptions(),))
        check(node.getParam("fillExtent") is None, "EdgeDistort has no fillExtent knob")
        check(amount.getValue() == 10.0, "Amount defaults to 10, got %r" % (amount.getValue(),))
        check(blur.getValue() == 10.0, "Blur defaults to 10, got %r" % (blur.getValue(),))

        def viewer_shot(state):
            crop("edgedistort_viewer_" + state, viewer_widget())

        def settle(label, transitions_before, need_render=False):
            ok = yield ("until", render_finished(transitions_before, need_render), RENDER_TIMEOUT_S)
            check(ok, "the viewer render for %s finishes (stale %r)" % (label, viewer_flag("natronViewerStale")))

        viewer_channels = viewer.getParam("displayChannels")
        require(viewer_channels is not None, "the Viewer has a displayChannels knob")

        def connect_viewer(shown, message):
            viewer.disconnectInput(0)
            require(viewer.connectInput(0, shown), message)

        def input_shot(state, shown, channels):
            before = stale_transitions()
            connect_viewer(shown, "connect the Viewer to " + state)
            viewer_channels.set(channels)
            check(viewer_channels.getValue() == channels, "%s: the viewer shows display channels %d, got %r" % (state, channels, viewer_channels.getValue()))
            yield from settle(state, before, True)
            viewer_shot(state)

        def state_ok(label):
            check(not gt.viewer_messages(), "%s: the viewer shows no message, got %r" % (label, gt.viewer_messages()))
            check(gt.viewer_centre_colour() is not None, "%s: the viewer is up" % label)

        yield from settle("default", 0)
        state_ok("default")
        viewer_shot("default")

        for option in MATTE_OPTIONS:
            before = stale_transitions()
            matte_knob.set(option)
            yield from settle("Matte " + option, before)
            state_ok("Matte " + option)
            if option == "matteAlpha":
                viewer_shot("matte_alpha")
                yield from input_shot("matte_alpha_source", source, CHANNELS_RGB)
                yield from input_shot("matte_alpha_matte", matte, CHANNELS_ALPHA)
                before = stale_transitions()
                connect_viewer(node, "connect the Viewer back to EdgeDistort")
                viewer_channels.set(CHANNELS_RGB)
                yield from settle("Matte matteAlpha again", before, True)
        before = stale_transitions()
        matte_knob.set("sourceAlpha")
        yield from settle("Matte sourceAlpha", before)

        for value, state in ((3., "erode_pos"), (-3., "erode_neg")):
            before = stale_transitions()
            erode.setValue(value)
            yield from settle("Erode %g" % value, before, True)
            state_ok("Erode %g" % value)
            viewer_shot(state)
        before = stale_transitions()
        erode.setValue(0.)
        yield from settle("Erode 0", before)

        for value in (0., 0.2):
            before = stale_transitions()
            softness.setValue(value)
            yield from settle("Softness %g" % value, before)
            state_ok("Softness %g" % value)
        viewer_shot("softness")
        before = stale_transitions()
        softness.setValue(0.)
        yield from settle("Softness 0", before)

        for value, state in ((0., "amount_zero"), (30., "amount_large")):
            before = stale_transitions()
            amount.setValue(value)
            yield from settle("Amount %g" % value, before, True)
            state_ok("Amount %g" % value)
            viewer_shot(state)
        before = stale_transitions()
        amount.setValue(10.)
        yield from settle("Amount 10", before, True)

        for value, state in ((2., "blur_small"), (40., "blur_large")):
            before = stale_transitions()
            blur.setValue(value)
            yield from settle("Blur %g" % value, before, True)
            state_ok("Blur %g" % value)
            viewer_shot(state)
        before = stale_transitions()
        blur.setValue(10.)
        yield from settle("Blur 10", before, True)

        for option, state, labels in FILTER_STATES:
            before = stale_transitions()
            filter_knob.set(option)
            if option == "keys":
                clamp.setValue(True)
            elif option == "sinc":
                lobes.setValue(2)
            elif option == "bicubic":
                bicubic_b.setValue(0.0)
                bicubic_c.setValue(0.75)
            yield from settle("Filter " + option, before, True)
            state_ok("Filter " + option)
            viewer_shot(state)
            yield ("sleep", 300)
            panel_fits(panel_of(node), labels)
            if option in ("sinc", "bicubic"):
                crop("edgedistort_panel_" + option, panel_of(node))
        before = stale_transitions()
        clamp.setValue(False)
        filter_knob.set("cubic")
        yield from settle("Filter cubic", before, True)

        before = stale_transitions()
        require(node.connectInput(VECTOR_INPUT, vector), "connect the Constant to EdgeDistort's Vector input")
        yield from settle("Vector connected", before, True)
        state_ok("Vector connected")
        viewer_shot("vector")
        before = stale_transitions()
        node.disconnectInput(VECTOR_INPUT)
        yield from settle("Vector disconnected", before, True)
        state_ok("Vector disconnected")

        before = stale_transitions()
        mask_layer.setLayer("")
        yield from settle("Edge Mask Layer None", before)
        check(mask_layer.getLayer() == "", "Edge Mask Layer holds None, got %r" % (mask_layer.getLayer(),))
        state_ok("Edge Mask Layer None")
        viewer_shot("no_mask")
        panel_fits(panel_of(node))


    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
