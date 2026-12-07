"""EdgeDetail at 1920x1080: a CheckerBoard keyed into the alpha of a soft Rectangle as the plate, an EdgePush on it
with a smaller Radial on its Matte and its Edge Mask Layer set to a new edge.mask layer, the EdgePush on
EdgeDetail's Source, the plate on its Original, a Radial on its Mask input and a Viewer. The script checks the
node's three inputs and its knobs by label, then cycles Amount 0, 3 and back to 1, Size 0.5 and 8, Mask Source
through Source Layer, Mask Alpha and Mask Luminance (with the Mask input connected and disconnected), Source
Premultiplied, Original Premultiplied and Premultiply Output, checking after each change that the viewer renders,
shows no message and draws the image: the centre of the frame must hold lit pixels that vary. The Original is also
disconnected, when the Source must pass through. The properties panel,
opened at its natural size, must fit without a scrollbar, with every knob label on screen. Screenshots go to
$NATRON_GUI_TEST_OUT/shots/, one file each: edgedetail_panel.png, and the viewer for the default, amount_zero,
amount_large, size_small, size_large, mask_alpha, mask_luminance, mask_missing, premultiplied and no_original states
as edgedetail_viewer_<state>.png. For the default state the viewer is also pointed at the EdgePush alone and at the
plate alone, saved as edgedetail_viewer_default_source.png and edgedetail_viewer_default_original.png, so that the
result can be judged against its inputs.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m595_edgedetail.py <Natron.AppImage>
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
ORIGINAL_INPUT = 1
MASK_INPUT = 2
CHANNELS_RGB = 1
MASK_SOURCE_OPTIONS = ("sourceLayer", "maskAlpha", "maskLuminance")
KNOB_LABELS = (
    "Amount", "Size", "Mask Source", "Mask Layer", "Source Premultiplied", "Original Premultiplied",
    "Premultiply Output",
)
MASK_LAYER_ID = "edge"
# The share of the viewer, as (x1, x2, y1, y2) fractions of its width and height, sampled for content: it lies
# inside the framed 1920x1080 frame, clear of its border and label, and covers the plate.
CONTENT_AREA = (0.35, 0.65, 0.2, 0.8)
CONTENT_STEP = 3
CONTENT_LIT = 24
CONTENT_MIN_LIT_SHARE = 0.2
CONTENT_MIN_STDDEV = 8.0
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

    def content_stats(img):
        """The share of sampled pixels in CONTENT_AREA whose brightest channel exceeds CONTENT_LIT, and the
        standard deviation of that channel, from 0 to 255."""
        w, h = img.width(), img.height()
        values = []
        for y in range(int(h * CONTENT_AREA[2]), int(h * CONTENT_AREA[3]), CONTENT_STEP):
            for x in range(int(w * CONTENT_AREA[0]), int(w * CONTENT_AREA[1]), CONTENT_STEP):
                p = img.pixel(x, y)
                values.append(max((p >> 16) & 0xff, (p >> 8) & 0xff, p & 0xff))
        if not values:
            return 0.0, 0.0
        mean = sum(values) / float(len(values))
        variance = sum((v - mean) ** 2 for v in values) / float(len(values))
        return sum(1 for v in values if v > CONTENT_LIT) / float(len(values)), variance ** 0.5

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
            check(bar.maximum() == 0, "the EdgeDetail panel needs no scrolling (range %d)" % bar.maximum())
        for text in KNOB_LABELS + tuple(extra):
            found = label_widgets(panel, text)
            check(bool(found), "the panel shows the %s label" % text)
            for w in found:
                bottom = w.mapToGlobal(w.rect().bottomLeft()).y()
                check(0 <= bottom < height, "the %s label is on screen, bottom at %d" % (text, bottom))

    def steps():
        gt.section("edgedetail")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        gt.close_all_panels()
        screen = QGuiApplication.primaryScreen().geometry()
        check((screen.width(), screen.height()) == (1920, 1080), "the screen is 1920x1080, got %dx%d" % (screen.width(), screen.height()))

        frame = frame_size()
        plate = make_source(frame)
        matte = boxed_shape("Radial", "the EdgePush matte Radial", 200, -100, frame, MATTE_SEMI_AXES, 0.0)
        mask = boxed_shape("Radial", "the EdgeDetail mask Radial", 400, 100, frame, MATTE_SEMI_AXES, 60.0)
        push = make_node("EdgePush", "EdgePush", 0, 50)
        require(push.connectInput(0, plate), "connect the plate to EdgePush")
        require(push.connectInput(MATTE_INPUT, matte), "connect the matte to EdgePush's Matte input")
        push.getParam("matte").set("matteAlpha")
        require(app.addProjectLayer(MASK_LAYER_ID, MASK_LAYER_CHANNELS) is not None, "add the project layer %s.%s" % (MASK_LAYER_ID, MASK_LAYER_CHANNELS[0]))
        push_mask_layer = push.getParam("edgeMaskLayer")
        require(push_mask_layer is not None, "EdgePush has an edgeMaskLayer knob")
        push_mask_layer.setLayer(MASK_LAYER_ID)
        check(push_mask_layer.getLayer() == MASK_LAYER_ID, "EdgePush's Edge Mask Layer holds %s, got %r" % (MASK_LAYER_ID, push_mask_layer.getLayer()))

        node = make_node("EdgeDetail", "EdgeDetail", 0, 200)
        require(node.connectInput(0, push), "connect EdgePush to EdgeDetail's Source")
        require(node.connectInput(ORIGINAL_INPUT, plate), "connect the plate to EdgeDetail's Original input")
        inputs = [str(node.getInputLabel(i)) for i in range(3)] if hasattr(node, "getInputLabel") else None
        if inputs is not None:
            check(inputs == ["Source", "Original", "Mask"], "EdgeDetail's inputs are Source, Original and Mask, got %r" % (inputs,))
        check(node.getInput(0) is not None and node.getInput(ORIGINAL_INPUT) is not None, "EdgeDetail has its Source and Original connected")
        check(node.getInput(MASK_INPUT) is None, "EdgeDetail's Mask input starts disconnected")
        viewer = app.createNode("Viewer")
        require(viewer is not None, "create a Viewer", gt.plugin_problem("Viewer"))
        require(viewer.connectInput(0, node), "connect the Viewer to EdgeDetail")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is on screen")
        frame_viewer()

        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open EdgeDetail's settings panel")
        yield ("sleep", 800)
        panel = panel_of(node)
        panel_fits(panel)
        crop("edgedetail_panel", panel)

        amount = node.getParam("amount")
        size = node.getParam("size")
        mask_source = node.getParam("maskSource")
        mask_layer = node.getParam("maskLayer")
        source_premultiplied = node.getParam("sourcePremultiplied")
        original_premultiplied = node.getParam("originalPremultiplied")
        premultiply_output = node.getParam("premultiplyOutput")
        require(None not in (amount, size, mask_source, mask_layer, source_premultiplied, original_premultiplied, premultiply_output),
                "EdgeDetail has its amount, size, maskSource, maskLayer, sourcePremultiplied, originalPremultiplied and premultiplyOutput knobs")
        check(amount.getValue() == 1.0, "Amount defaults to 1, got %r" % (amount.getValue(),))
        check(size.getValue() == 2.0, "Size defaults to 2, got %r" % (size.getValue(),))
        check(tuple(mask_source.getOptions()) == MASK_SOURCE_OPTIONS, "Mask Source offers its three options in order, got %r" % (mask_source.getOptions(),))
        check(not source_premultiplied.getValue() and not original_premultiplied.getValue() and not premultiply_output.getValue(),
              "the premultiply knobs default to off")

        def viewer_shot(state):
            crop("edgedetail_viewer_" + state, viewer_widget())
            img = grab_viewer()
            check(img is not None, "%s: the viewer can be grabbed" % state)
            if img is None:
                return
            lit, spread = content_stats(img)
            check(lit >= CONTENT_MIN_LIT_SHARE and spread >= CONTENT_MIN_STDDEV,
                  "%s: the viewer draws the image, %.0f%% lit (at least %.0f%%), spread %.1f (at least %.1f)"
                  % (state, 100 * lit, 100 * CONTENT_MIN_LIT_SHARE, spread, CONTENT_MIN_STDDEV))

        def settle(label, transitions_before, need_render=False):
            ok = yield ("until", render_finished(transitions_before, need_render), RENDER_TIMEOUT_S)
            check(ok, "the viewer render for %s finishes (stale %r)" % (label, viewer_flag("natronViewerStale")))

        viewer_channels = viewer.getParam("displayChannels")
        require(viewer_channels is not None, "the Viewer has a displayChannels knob")

        def connect_viewer(shown, message):
            viewer.disconnectInput(0)
            require(viewer.connectInput(0, shown), message)

        def input_shot(state, shown):
            before = stale_transitions()
            connect_viewer(shown, "connect the Viewer to " + state)
            viewer_channels.set(CHANNELS_RGB)
            yield from settle(state, before, True)
            viewer_shot(state)

        def state_ok(label):
            check(not gt.viewer_messages(), "%s: the viewer shows no message, got %r" % (label, gt.viewer_messages()))
            check(gt.viewer_centre_colour() is not None, "%s: the viewer is up" % label)

        yield from settle("default", 0)
        state_ok("default")
        viewer_shot("default")
        yield from input_shot("default_source", push)
        yield from input_shot("default_original", plate)
        before = stale_transitions()
        connect_viewer(node, "connect the Viewer back to EdgeDetail")
        yield from settle("EdgeDetail again", before, True)

        for value, state in ((0., "amount_zero"), (3., "amount_large")):
            before = stale_transitions()
            amount.setValue(value)
            yield from settle("Amount %g" % value, before, True)
            state_ok("Amount %g" % value)
            viewer_shot(state)
        before = stale_transitions()
        amount.setValue(1.)
        yield from settle("Amount 1", before, True)

        for value, state in ((0.5, "size_small"), (8., "size_large")):
            before = stale_transitions()
            size.setValue(value)
            yield from settle("Size %g" % value, before, True)
            state_ok("Size %g" % value)
            viewer_shot(state)
        before = stale_transitions()
        size.setValue(2.)
        yield from settle("Size 2", before, True)

        before = stale_transitions()
        mask_source.set("maskAlpha")
        yield from settle("Mask Alpha without a Mask", before, True)
        state_ok("Mask Alpha without a Mask")
        viewer_shot("mask_missing")
        before = stale_transitions()
        require(node.connectInput(MASK_INPUT, mask), "connect the Radial to EdgeDetail's Mask input")
        yield from settle("Mask Alpha", before, True)
        state_ok("Mask Alpha")
        viewer_shot("mask_alpha")
        before = stale_transitions()
        mask_source.set("maskLuminance")
        yield from settle("Mask Luminance", before, True)
        state_ok("Mask Luminance")
        viewer_shot("mask_luminance")
        before = stale_transitions()
        node.disconnectInput(MASK_INPUT)
        mask_source.set("sourceLayer")
        yield from settle("Source Layer", before, True)
        state_ok("Source Layer")

        before = stale_transitions()
        source_premultiplied.setValue(True)
        original_premultiplied.setValue(True)
        premultiply_output.setValue(True)
        yield from settle("the premultiply knobs", before, True)
        state_ok("the premultiply knobs")
        viewer_shot("premultiplied")
        before = stale_transitions()
        source_premultiplied.setValue(False)
        original_premultiplied.setValue(False)
        premultiply_output.setValue(False)
        yield from settle("the premultiply knobs off", before, True)

        before = stale_transitions()
        node.disconnectInput(ORIGINAL_INPUT)
        yield from settle("Original disconnected", before, True)
        state_ok("Original disconnected")
        viewer_shot("no_original")
        panel_fits(panel_of(node))


    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
