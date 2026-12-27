"""SplineWarp's Output UV and Output Vector layers from the GUI.

A CheckerBoard feeds a SplineWarp whose one link moves a rectangle left. Its UV layer feeds an
STMap over the CheckerBoard and its vector layer an IDistort over the CheckerBoard; all three use
the Impulse filter, so each rebuild is the warp exactly.

Sections:
  - knobs: Output UV Layer and Output Vector Layer are greyed out until Output UV and Output Vector
    are on, and then name SplineWarpUV and SplineWarpVector.
  - panel: the four knobs are on screen on the SplineWarp's Warp page.
  - layers: the viewer's Layer menu offers both layers. SplineWarpUV shows U growing to the right
    in red, V growing upward in green and no blue; SplineWarpVector shows the leftward move as
    bright red inside the moved rectangle.
  - rebuilds: the STMap and the IDistort equal the SplineWarp's colour output, which differs from
    the CheckerBoard around the link.
Every pixel is read from screen grabs of the viewer with all panels closed, so no curve overlay is
drawn into them, and each comparison is between two grabs of the same display pipeline.
Screenshots: m324-panel.png, m324-warp.png, m324-uv-layer.png, m324-vector-layer.png,
m324-stmap.png, m324-idistort.png in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m324_splinewarp_outputs.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
RENDER_TIMEOUT_S = 90.0
WATCHDOG_S = 420
SETTLE_MS = 500
RENDER_MS = 3000
STEADY_S = 0.75
CONSTANT_ID = "Constant"
CHECKER_ID = "CheckerBoard"
SPLINEWARP_ID = "SplineWarp"
STMAP_ID = "STMap"
IDISTORT_ID = "IDistort"
STMAP_UV_INPUT = 0
STMAP_SOURCE_INPUT = 1
IDISTORT_SOURCE_INPUT = 0
IDISTORT_UV_INPUT = 1
VIEW_NAME = "Un-tone-mapped"
LAYER_MENU_TOOLTIP = "The layer that the Viewer node will fetch"
COLOUR_LAYER = "rgba"
UV_LAYER = "SplineWarpUV"
VECTOR_LAYER = "SplineWarpVector"
FILTER = "impulse"
BOX_SIZE = 64.0
SHIFT = BOX_SIZE / 2.0
# Fractions of the frame's size (x0, y0, x1, y1), y up: the destination rectangle; the source
# rectangle lies SHIFT pixels right of it, so the warp moves the image left and the vectors point
# right.
LINK_RECT = (0.35, 0.08, 0.65, 0.22)
# Bands as fractions of the frame on screen (x0, y0, x1, y1), y down.
INNER_BAND = (0.1, 0.1, 0.9, 0.9)
MOVED_BAND = (0.38, 0.8, 0.62, 0.9)
LEFT_BAND = (0.1, 0.4, 0.2, 0.6)
RIGHT_BAND = (0.8, 0.4, 0.9, 0.6)
TOP_BAND = (0.4, 0.1, 0.6, 0.2)
LOW_BAND = (0.4, 0.6, 0.6, 0.7)
# Two grabs of the same pixels may differ by a level where the viewer dithers to 8 bits.
SAME_LEVELS = 2
# A moved box edge changes a pixel by far more: the boxes are about 100 levels apart.
MOVED_LEVELS = 20
MOVED_SOME = 0.1
# U and V each grow by over half the frame between the bands compared.
GRADIENT_LEVELS = 40
# X is SHIFT pixels inside the moved rectangle, far past 1, so it shows saturated.
BRIGHT_LEVELS = 200
DATA_KNOBS = (("outputUV", "Output UV"), ("outputUVLayer", "Output UV Layer"),
              ("outputVector", "Output Vector"), ("outputVectorLayer", "Output Vector Layer"))

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QMetaObject, QPoint, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QScrollArea, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Python wrappers die with their parent wrapper, so every one used later is held here.
    held = []

    def hold(obj):
        if obj is not None and not any(x is obj for x in held):
            held.append(obj)
        return obj

    def visible_of(name):
        return [w for w in gt.widgets_of(name) if w.isVisible()]

    def viewer_gl():
        gls = visible_of("ViewerGL")
        return hold(gls[0]) if gls else None

    def choose_view():
        for w in gt.widgets_of("ComboBox"):
            try:
                if not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
                if VIEW_NAME in items:
                    hold(w)
                    QMetaObject.invokeMethod(w, "setCurrentIndex", Q_ARG(int, items.index(VIEW_NAME)))
                    QApplication.processEvents()
                    return str(w.property("natronCurrentText")) == VIEW_NAME
            except RuntimeError:
                continue
        return False

    def layer_combo():
        """The viewer's Layer menu, told from its Alpha Channel menu by its tooltip."""
        for c in gt.widgets_of("ComboBox"):
            try:
                if c.isVisible() and LAYER_MENU_TOOLTIP in (c.toolTip() or ""):
                    return hold(c), [str(i) for i in (c.property("natronItems") or [])]
            except RuntimeError:
                continue
        return None, []

    def layer_index(items, name):
        return next((i for i, t in enumerate(items) if t.lower() == name.lower()), None)

    def grab_viewer():
        """A screen grab of the viewer (a widget grab of the GL viewer can come out blank under
        llvmpipe)."""
        QApplication.processEvents()
        gl = viewer_gl()
        if gl is None:
            return None
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def steady(viewer, layer):
        """A predicate true once the viewer's layer knob is layer and its grab has not changed for
        STEADY_S: the viewer draws tiles as they finish."""
        seen = []
        since = [0.0]

        def settled():
            p = viewer.getParam("layer")
            if p is None or str(p.getLayer()) != layer:
                return False
            image = grab_viewer()
            if image is None:
                return False
            signature = tuple(image.pixel(x, y) for y in range(0, image.height(), 8) for x in range(0, image.width(), 8))
            if not seen or seen[-1] != signature:
                del seen[:]
                seen.append(signature)
                since[0] = time.time()
            return time.time() - since[0] >= STEADY_S

        return settled

    def is_red(c):
        return c.red() > c.green() + 60 and c.red() > c.blue() + 60

    def image_span(img):
        """(x0, y0, x1, y1) of the red pixels of a grab: the frame of a red Constant on screen."""
        xs, ys = [], []
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                if is_red(img.pixelColor(x, y)):
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return min(xs), min(ys), max(xs) + 2, max(ys) + 2

    def band_pixels(span, band):
        x0, y0, x1, y1 = span
        bx0, by0, bx1, by1 = band
        px0, px1 = int(x0 + bx0 * (x1 - x0)), int(x0 + bx1 * (x1 - x0))
        py0, py1 = int(y0 + by0 * (y1 - y0)), int(y0 + by1 * (y1 - y0))
        return [(x, y) for y in range(py0, py1, 2) for x in range(px0, px1, 2)]

    def compare(a, b, span, band):
        """(the fraction of band's pixels that differ by more than MOVED_LEVELS in some channel,
        the largest channel difference) between grabs a and b."""
        points = band_pixels(span, band)
        moved = 0
        largest = 0
        for x, y in points:
            ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
            d = max(abs(ca.red() - cb.red()), abs(ca.green() - cb.green()), abs(ca.blue() - cb.blue()))
            largest = max(largest, d)
            if d > MOVED_LEVELS:
                moved += 1
        return (moved / float(len(points)) if points else -1.0), largest

    def band_stats(img, span, band):
        """(mean red, mean green, mean blue, largest blue) over band's pixels of img."""
        points = band_pixels(span, band)
        sums = [0, 0, 0]
        blue_max = 0
        for x, y in points:
            c = img.pixelColor(x, y)
            sums[0] += c.red()
            sums[1] += c.green()
            sums[2] += c.blue()
            blue_max = max(blue_max, c.blue())
        n = float(max(1, len(points)))
        return sums[0] / n, sums[1] / n, sums[2] / n, blue_max

    def choose_layer(viewer, name):
        """Steps that pick name in the viewer's Layer menu and wait for the viewer to settle on it;
        returns the grab, or None when the menu does not offer name."""
        ok = yield ("until", lambda: layer_combo()[0] is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer's Layer menu is on screen")
        combo, items = layer_combo()
        index = layer_index(items, name)
        if index is None:
            report("NOTE viewer Layer menu: %r" % (items,))
            return None
        QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
        QApplication.processEvents()
        ok = yield ("until", steady(viewer, items[index]), RENDER_TIMEOUT_S)
        check(ok, "picking %s in the Layer menu sets the viewer's layer and the viewer settles" % items[index])
        check(not gt.viewer_messages(), "the viewer shows no error on %s (%r)" % (name, gt.viewer_messages()))
        return grab_viewer()

    def show(viewer, node, layer=COLOUR_LAYER):
        """Steps that point the viewer's input at node, show its layer and let it render; returns
        the grab."""
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "the Viewer shows %s" % node.getScriptName())
        gt.close_all_panels()
        app.clearSelection()
        yield ("sleep", RENDER_MS)
        img = yield from choose_layer(viewer, layer)
        require(img is not None, "the viewer's Layer menu offers %s for %s" % (layer, node.getScriptName()))
        return img

    def node_graph_view():
        views = visible_of("NodeGraph")
        return views[0] if views else None

    def scroll_area_of(widget):
        """The nearest QScrollArea holding widget: the Properties bin's scroll area scrolls every
        open panel."""
        w = widget.parentWidget()
        while w is not None:
            if isinstance(w, QScrollArea):
                return w
            w = w.parentWidget()
        return None

    def warp_page_tabs():
        for panel in visible_of("NodeSettingsPanel"):
            for tabs in panel.findChildren(QTabWidget):
                if any(tabs.tabText(i) == "Warp" for i in range(tabs.count())):
                    return hold(panel), hold(tabs)
        return None, None

    def knob_label(panel, text):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.text().strip().rstrip(":").strip() == text:
                    return w
            except RuntimeError:
                continue
        return None

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def use_impulse(node):
        p = param(node, "filter")
        p.set(FILTER)
        require(p.getOption(p.getValue()) == FILTER, "%s filters with %s (got %r)"
                % (node.getScriptName(), FILTER, p.getOption(p.getValue())))

    def steps():
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        gt.close_all_panels()
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        check(choose_view(), "the viewer's View menu is set to " + VIEW_NAME)

        gt.section("calibrate")
        calib = app.createNode(CONSTANT_ID)
        require(calib is not None, "created the calibration Constant", gt.plugin_problem(CONSTANT_ID))
        calib.getParam("color").set(0.8, 0.1, 0.1, 1.0)
        img = yield from show(viewer, calib)
        span = image_span(img) if img is not None else None
        require(span is not None, "the Constant's frame is on screen")
        report("NOTE frame on screen at %r" % (span,))
        rod = calib.getRegionOfDefinition(1, 0)
        fw, fh = rod.x2 - rod.x1, rod.y2 - rod.y1
        require(fw > 0 and fh > 0, "the frame has a size (%r x %r)" % (fw, fh))
        calib.destroy()

        checker = app.createNode(CHECKER_ID)
        require(checker is not None, "created a CheckerBoard", gt.plugin_problem(CHECKER_ID))
        checker.getParam("boxSize").set(BOX_SIZE, BOX_SIZE)
        checker.getParam("centerlineWidth").set(0.0)
        checker.setPosition(0, 0)
        warp = app.createNode(SPLINEWARP_ID)
        require(warp is not None, "created a SplineWarp", gt.plugin_problem(SPLINEWARP_ID))
        warp.setPosition(0, 200)
        require(warp.connectInput(0, checker), "connected the CheckerBoard to the SplineWarp")
        use_impulse(warp)

        stmap = app.createNode(STMAP_ID)
        require(stmap is not None, "created an STMap", gt.plugin_problem(STMAP_ID))
        stmap.setPosition(-200, 400)
        require(stmap.connectInput(STMAP_UV_INPUT, warp), "connected the SplineWarp to the STMap's UV input")
        require(stmap.connectInput(STMAP_SOURCE_INPUT, checker), "connected the CheckerBoard to the STMap's Source input")
        use_impulse(stmap)
        idistort = app.createNode(IDISTORT_ID)
        require(idistort is not None, "created an IDistort", gt.plugin_problem(IDISTORT_ID))
        idistort.setPosition(200, 400)
        require(idistort.connectInput(IDISTORT_SOURCE_INPUT, checker), "connected the CheckerBoard to the IDistort's Source input")
        require(idistort.connectInput(IDISTORT_UV_INPUT, warp), "connected the SplineWarp to the IDistort's UV input")
        use_impulse(idistort)
        viewer.setPosition(0, 600)

        roto = hold(warp.getRotoContext())
        sw = hold(warp.getSplineWarp())
        require(roto is not None and sw is not None, "the SplineWarp has curves and links")
        lx0, ly0 = rod.x1 + LINK_RECT[0] * fw, rod.y1 + LINK_RECT[1] * fh
        lx1, ly1 = rod.x1 + LINK_RECT[2] * fw, rod.y1 + LINK_RECT[3] * fh
        curves = []
        for dx in (SHIFT, 0.0):
            curve = hold(roto.createBezier(lx0 + dx, ly0, 1.0))
            require(curve is not None, "created a link curve")
            for x, y in ((lx1 + dx, ly0), (lx1 + dx, ly1), (lx0 + dx, ly1)):
                curve.addControlPoint(x, y)
            curve.setCurveFinished(True)
            curves.append(curve)
        link = hold(sw.link(curves[0], curves[1]))
        require(link is not None, "linked a rectangle to the same rectangle %g pixels left" % SHIFT)

        gt.section("knobs")
        output_uv = param(warp, "outputUV")
        uv_layer = param(warp, "outputUVLayer")
        output_vector = param(warp, "outputVector")
        vector_layer = param(warp, "outputVectorLayer")
        check(not output_uv.getValue() and not output_vector.getValue(), "Output UV and Output Vector are off by default")
        check(not uv_layer.getIsEnabled() and not vector_layer.getIsEnabled(),
              "the layer selectors are greyed out while their outputs are off")
        output_uv.set(True)
        output_vector.set(True)
        check(output_uv.getValue() and output_vector.getValue(), "turned Output UV and Output Vector on")
        check(uv_layer.getIsEnabled() and vector_layer.getIsEnabled(), "the layer selectors are enabled once their outputs are on")
        check(str(uv_layer.getLayer()) == UV_LAYER, "Output UV Layer is %s (%r)" % (UV_LAYER, uv_layer.getLayer()))
        check(str(vector_layer.getLayer()) == VECTOR_LAYER,
              "Output Vector Layer is %s (%r)" % (VECTOR_LAYER, vector_layer.getLayer()))
        param(stmap, "channelU").set(UV_LAYER + ".U")
        param(stmap, "channelV").set(UV_LAYER + ".V")
        check(param(stmap, "channelU").get() == UV_LAYER + ".U" and param(stmap, "channelV").get() == UV_LAYER + ".V",
              "the STMap reads %s.U and %s.V (%r, %r)"
              % (UV_LAYER, UV_LAYER, param(stmap, "channelU").get(), param(stmap, "channelV").get()))
        param(idistort, "channelU").set(VECTOR_LAYER + ".X")
        param(idistort, "channelV").set(VECTOR_LAYER + ".Y")
        check(param(idistort, "channelU").get() == VECTOR_LAYER + ".X" and param(idistort, "channelV").get() == VECTOR_LAYER + ".Y",
              "the IDistort reads %s.X and %s.Y (%r, %r)"
              % (VECTOR_LAYER, VECTOR_LAYER, param(idistort, "channelU").get(), param(idistort, "channelV").get()))

        gt.section("panel")
        view = hold(node_graph_view())
        require(view is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(warp, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: warp_page_tabs()[1] is not None, POLL_TIMEOUT_S)
        require(ok, "opened the SplineWarp's settings panel")
        panel, tabs = warp_page_tabs()
        tabs.setCurrentIndex(next(i for i in range(tabs.count()) if tabs.tabText(i) == "Warp"))
        yield ("sleep", SETTLE_MS)
        labels = [(text, hold(knob_label(panel, text))) for _, text in DATA_KNOBS]
        area = hold(scroll_area_of(panel))
        if area is not None and labels[-1][1] is not None:
            area.ensureWidgetVisible(labels[-1][1])
            yield ("sleep", SETTLE_MS)
        screen = QGuiApplication.primaryScreen().geometry()
        report("NOTE screen %dx%d" % (screen.width(), screen.height()))
        for text, w in labels:
            if w is None:
                check(False, "the Warp page shows a %s label" % text)
                continue
            box = QRect(w.mapToGlobal(QPoint(0, 0)), w.size())
            on_screen = screen.contains(box)
            if area is not None:
                viewport = area.viewport()
                on_screen = on_screen and QRect(viewport.mapToGlobal(QPoint(0, 0)), viewport.size()).contains(box)
            check(w.isVisible() and on_screen, "the %s label is on screen (%r)" % (text, box.getRect()))
        gt.shot("m324-panel.png")

        gt.section("layers")
        source = yield from show(viewer, checker)
        require(source is not None, "grabbed the CheckerBoard")
        warped = yield from show(viewer, warp)
        gt.shot("m324-warp.png")
        moved, _ = compare(warped, source, span, MOVED_BAND)
        report("NOTE %.3f of the moved band differs from the CheckerBoard" % moved)
        check(moved > MOVED_SOME, "the warp moves the CheckerBoard around the link (%.3f of the band changed, over %.2f)"
              % (moved, MOVED_SOME))

        uv = yield from choose_layer(viewer, UV_LAYER)
        require(uv is not None, "the viewer's Layer menu offers %s" % UV_LAYER)
        gt.shot("m324-uv-layer.png")
        left, right = band_stats(uv, span, LEFT_BAND), band_stats(uv, span, RIGHT_BAND)
        top, low = band_stats(uv, span, TOP_BAND), band_stats(uv, span, LOW_BAND)
        _, _, _, blue = band_stats(uv, span, INNER_BAND)
        report("NOTE %s: red left %.0f right %.0f, green low %.0f top %.0f, largest blue %d"
               % (UV_LAYER, left[0], right[0], low[1], top[1], blue))
        check(right[0] > left[0] + GRADIENT_LEVELS, "%s: U (red) grows to the right (%.0f to %.0f)" % (UV_LAYER, left[0], right[0]))
        check(top[1] > low[1] + GRADIENT_LEVELS, "%s: V (green) grows upward (%.0f to %.0f)" % (UV_LAYER, low[1], top[1]))
        check(blue <= SAME_LEVELS, "%s: B (blue) is 0 (largest %d levels)" % (UV_LAYER, blue))

        vectors = yield from choose_layer(viewer, VECTOR_LAYER)
        require(vectors is not None, "the viewer's Layer menu offers %s" % VECTOR_LAYER)
        gt.shot("m324-vector-layer.png")
        inside = band_stats(vectors, span, MOVED_BAND)
        report("NOTE %s: mean red %.0f inside the moved rectangle" % (VECTOR_LAYER, inside[0]))
        check(inside[0] > BRIGHT_LEVELS, "%s: X (red) is the %g-pixel move inside the moved rectangle (mean %.0f levels)"
              % (VECTOR_LAYER, SHIFT, inside[0]))
        _, differs = compare(vectors, uv, span, INNER_BAND)
        check(differs > MOVED_LEVELS, "the two layers show different data (largest difference %d levels)" % differs)

        gt.section("rebuilds")
        for node, name, shot_name in ((stmap, "STMap", "m324-stmap.png"), (idistort, "IDistort", "m324-idistort.png")):
            rebuilt = yield from show(viewer, node)
            gt.shot(shot_name)
            _, largest = compare(rebuilt, warped, span, INNER_BAND)
            _, moved_largest = compare(rebuilt, warped, span, MOVED_BAND)
            report("NOTE %s against the SplineWarp: largest difference %d levels, %d in the moved band"
                   % (name, largest, moved_largest))
            check(largest <= SAME_LEVELS, "the %s rebuild equals the SplineWarp's output (largest difference %d levels)"
                  % (name, largest))
            check(moved_largest <= SAME_LEVELS, "the %s rebuild equals the SplineWarp around the link (largest %d levels)"
                  % (name, moved_largest))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
