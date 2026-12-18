"""SplineWarp's Map input from the GUI.

A CheckerBoard feeds a SplineWarp whose one link moves a rectangle right. Boundary BBox is off, so
no format edge is held still and the thin-plate spline turns the link into the same move everywhere. A horizontal Ramp, black and transparent left of 35% of the
frame and white and opaque right of 65%, feeds the Map input; Map Channel stays on its default,
alpha, which the Ramp fills.

Sections:
  - no-map: with the Map disconnected the whole frame moves.
  - ramp-map: the Ramp connected. The white end moves as far as with no Map, the middle moves less,
    and the black end equals the CheckerBoard.
  - invert-map: Invert Map on swaps the ends: the white end equals the CheckerBoard and the black
    end moves further than the middle.
  - warp-page: the Map knobs sit in the Map group on the Warp page; the group is closed by default,
    and open they are on screen.
Every pixel is read from screen grabs of the viewer with all panels closed, so no curve overlay is
drawn into them, and each comparison is between two grabs of the same display pipeline.
Screenshots: m323-no-map.png, m323-ramp-map.png, m323-invert-map.png, m323-warp-page-closed.png, m323-warp-page-open.png in
$NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m323_splinewarp_map.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 300
SETTLE_MS = 500
RENDER_MS = 3000
CONSTANT_ID = "Constant"
CHECKER_ID = "CheckerBoard"
RAMP_ID = "Ramp"
SPLINEWARP_ID = "SplineWarp"
VIEW_NAME = "Un-tone-mapped"
MAP_INPUT = 3
BOX_SIZE = 64.0
# Half a box: a full move changes half the pixels of a band, a half move a quarter.
SHIFT = BOX_SIZE / 2.0
# Fractions of the frame's width where the Ramp is black and where it is white.
RAMP_BLACK_AT = 0.35
RAMP_WHITE_AT = 0.65
# Bands as fractions of the frame on screen (x0, y0, x1, y1), y down. The link's curves are below
# them, though no band depends on that: the move is the same everywhere.
BLACK_BAND = (0.05, 0.3, 0.28, 0.6)
MID_BAND = (0.46, 0.3, 0.54, 0.6)
WHITE_BAND = (0.72, 0.3, 0.95, 0.6)
# Fractions of the frame's size (x0, y0, x1, y1), y up.
LINK_RECT = (0.35, 0.08, 0.65, 0.22)
# Two grabs of the same pixels may differ by a level where the viewer dithers to 8 bits.
SAME_LEVELS = 2
# A moved box edge changes a pixel by far more: the boxes are 0.1 and 0.5, about 100 levels apart.
MOVED_LEVELS = 20
MOVED_ALL = 0.3
MOVED_SOME = 0.1
FADE_MARGIN = 0.1
MAP_KNOBS = (("mapChannel", "Map Channel"), ("mapInvert", "Invert Map"),
             ("mapResponse", "Map Response"), ("mapGamma", "Map Gamma"))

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

    def grab_viewer():
        """A screen grab of the viewer (a widget grab of the GL viewer can come out blank under
        llvmpipe)."""
        QApplication.processEvents()
        gl = viewer_gl()
        if gl is None:
            return None
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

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

    def show(viewer, node):
        """Steps that point the viewer's input at node and let it render; returns the grab."""
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "the Viewer shows %s" % node.getScriptName())
        gt.close_all_panels()
        app.clearSelection()
        yield ("sleep", RENDER_MS)
        return grab_viewer()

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
        warp.setPosition(0, 300)
        require(warp.connectInput(0, checker), "connected the CheckerBoard to the SplineWarp")
        # With the format's edges held still the move eases out away from the link and barely reaches
        # the bands.
        boundary = warp.getParam("boundaryBBox")
        require(boundary is not None, "the SplineWarp has a Boundary BBox parameter")
        boundary.set(False)
        require(not boundary.getValue(), "turned Boundary BBox off")
        ramp = app.createNode(RAMP_ID)
        require(ramp is not None, "created a Ramp", gt.plugin_problem(RAMP_ID))
        ramp.setPosition(300, 150)
        ramp.getParam("point0").set(rod.x1 + RAMP_BLACK_AT * fw, rod.y1 + 0.5 * fh)
        ramp.getParam("point1").set(rod.x1 + RAMP_WHITE_AT * fw, rod.y1 + 0.5 * fh)
        ramp.getParam("color0").set(0.0, 0.0, 0.0, 0.0)
        ramp.getParam("color1").set(1.0, 1.0, 1.0, 1.0)
        viewer.setPosition(0, 600)

        roto = hold(warp.getRotoContext())
        sw = hold(warp.getSplineWarp())
        require(roto is not None and sw is not None, "the SplineWarp has curves and links")
        lx0, ly0 = rod.x1 + LINK_RECT[0] * fw, rod.y1 + LINK_RECT[1] * fh
        lx1, ly1 = rod.x1 + LINK_RECT[2] * fw, rod.y1 + LINK_RECT[3] * fh
        curves = []
        for dx in (0.0, SHIFT):
            curve = hold(roto.createBezier(lx0 + dx, ly0, 1.0))
            require(curve is not None, "created a link curve")
            for x, y in ((lx1 + dx, ly0), (lx1 + dx, ly1), (lx0 + dx, ly1)):
                curve.addControlPoint(x, y)
            curve.setCurveFinished(True)
            curves.append(curve)
        link = hold(sw.link(curves[0], curves[1]))
        require(link is not None, "linked a rectangle to the same rectangle %g pixels right" % SHIFT)

        source = yield from show(viewer, checker)
        require(source is not None, "grabbed the CheckerBoard")

        gt.section("no-map")
        unmapped = yield from show(viewer, warp)
        gt.shot("m323-no-map.png")
        for name, band in (("black", BLACK_BAND), ("middle", MID_BAND), ("white", WHITE_BAND)):
            moved, _ = compare(unmapped, source, span, band)
            report("NOTE no Map: %.3f of the %s band moved" % (moved, name))
            check(moved > MOVED_ALL, "with no Map the %s band moves (%.3f of it changed, over %.2f)"
                  % (name, moved, MOVED_ALL))

        gt.section("ramp-map")
        param = warp.getParam("mapChannel")
        check(param is not None, "the SplineWarp has a Map Channel parameter")
        require(warp.connectInput(MAP_INPUT, ramp), "connected the Ramp to the SplineWarp's Map input")
        mapped = yield from show(viewer, warp)
        gt.shot("m323-ramp-map.png")
        white, _ = compare(mapped, source, span, WHITE_BAND)
        middle, _ = compare(mapped, source, span, MID_BAND)
        black, black_largest = compare(mapped, source, span, BLACK_BAND)
        _, white_vs_unmapped = compare(mapped, unmapped, span, WHITE_BAND)
        report("NOTE ramp Map: moved white %.3f, middle %.3f, black %.3f; black end differs from the "
               "CheckerBoard by at most %d levels, white end from no Map by %d"
               % (white, middle, black, black_largest, white_vs_unmapped))
        check(white > middle + FADE_MARGIN,
              "the white end moves further than the middle (%.3f against %.3f)" % (white, middle))
        check(middle > MOVED_SOME, "the middle still moves (%.3f of it changed, over %.2f)" % (middle, MOVED_SOME))
        check(black_largest <= SAME_LEVELS,
              "the black end equals the CheckerBoard (largest difference %d levels)" % black_largest)
        check(white_vs_unmapped <= SAME_LEVELS,
              "the white end equals the warp with no Map (largest difference %d levels)" % white_vs_unmapped)

        gt.section("invert-map")
        invert = warp.getParam("mapInvert")
        require(invert is not None, "the SplineWarp has an Invert Map parameter")
        invert.set(True)
        inverted = yield from show(viewer, warp)
        gt.shot("m323-invert-map.png")
        white, white_largest = compare(inverted, source, span, WHITE_BAND)
        middle, _ = compare(inverted, source, span, MID_BAND)
        black, _ = compare(inverted, source, span, BLACK_BAND)
        _, black_vs_unmapped = compare(inverted, unmapped, span, BLACK_BAND)
        report("NOTE inverted Map: moved white %.3f, middle %.3f, black %.3f; white end differs from the "
               "CheckerBoard by at most %d levels, black end from no Map by %d"
               % (white, middle, black, white_largest, black_vs_unmapped))
        check(black > middle + FADE_MARGIN,
              "with Invert Map the black end moves further than the middle (%.3f against %.3f)" % (black, middle))
        check(middle > MOVED_SOME, "with Invert Map the middle still moves (%.3f, over %.2f)" % (middle, MOVED_SOME))
        check(white_largest <= SAME_LEVELS,
              "with Invert Map the white end equals the CheckerBoard (largest difference %d levels)" % white_largest)
        check(black_vs_unmapped <= SAME_LEVELS,
              "with Invert Map the black end equals the warp with no Map (largest difference %d levels)"
              % black_vs_unmapped)

        gt.section("warp-page")
        for name, _ in MAP_KNOBS:
            param = warp.getParam(name)
            parent = param.getParent() if param is not None else None
            label = parent.getLabel() if parent is not None else None
            check(label == "Map", "%s is in the Map group (%r)" % (name, label))
        group = warp.getParam("map")
        require(group is not None, "the SplineWarp has a map group")
        check(group.getIsOpened() is False, "the Map group is closed by default")
        check(group.getParent().getLabel() == "Warp", "the Map group is on the Warp page")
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
        gt.shot("m323-warp-page-closed.png")
        group.setOpened(True)
        yield ("sleep", SETTLE_MS)
        labels = [(text, hold(knob_label(panel, text))) for _, text in MAP_KNOBS]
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
        gt.shot("m323-warp-page-open.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
