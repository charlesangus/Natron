"""Checks that SVG node icons are drawn sharp at every graph zoom, and times a zoom sweep over 1000 nodes.

Usage, from the repository root:
    GUI_TEST_TIMEOUT=1500 Tests/gui/run-gui-test.sh Tests/gui/m1135_vector_icons.py [natron-binary-or-AppImage]

Sharpness: an AddLayers node is zoomed to 0.5, 1, 3 and 8, left to settle past the icon re-render delay,
and the icon's region of a grab of the graph is compared with a direct render of the icon's SVG at the
same device size. Colour is left out of the comparison: both images are turned into coverage (0 for the
background under the icon, 1 for the full ink), so the check holds for any theme colour, and the mean
absolute coverage difference must stay within MEAN_COVERAGE_TOLERANCE. Each zoom reports its measured
value on a NOTE line, so the tolerance can be tightened from real runs.

Sweep: 1000 AddLayers nodes are laid out in a grid and the graph is zoomed from far out to close in and
back, repainting after every step, SWEEP_REPS times. The line
    NOTE RECORD zoom sweep, 1000 nodes, icons=<svg|png>: median <seconds> s (runs ...)
is the figure to compare between builds. With M1135_SWEEP_BASELINE_S set to the median of a reference build
(for example a main-branch AppImage run on the same host), the median must stay within SWEEP_TOLERANCE of it;
without it the comparison is left to whoever reads the NOTE lines. On a build whose AddLayers icon is a PNG the sharpness checks
are skipped (a NOTE says so) and only the sweep is timed.

Pass: exit status 0 and "SUMMARY 0 failure(s)" in $NATRON_GUI_TEST_OUT/results.txt.
"""
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
CREATE_TIMEOUT_S = 600.0
WATCHDOG_S = 1500
PLUGIN_ID = "AddLayers"
SVG_RESOURCE = ":/Resources/Images/NativeNodes/AddLayers.svg"
ZOOMS = [0.5, 1.0, 3.0, 8.0]
SETTLE_MS = 700
MEAN_COVERAGE_TOLERANCE = 0.06
MIN_INK_DISTANCE = 20.0
# ThemedIcon::strokeWidthFor(): the stroke holds this width down to STROKE_HOLD_SIZE logical px,
# then thickens so it keeps its weight on screen, up to STROKE_MAX.
STROKE_WIDTH = 1.5
STROKE_HOLD_SIZE = 18
STROKE_MAX = 2.5
SWEEP_TOLERANCE = 0.10
SWEEP_NODES = 1000
SWEEP_COLUMNS = 40
SWEEP_STEP_X = 120.0
SWEEP_STEP_Y = 100.0
SWEEP_ZOOM_MIN = 0.15
SWEEP_ZOOM_MAX = 6.0
SWEEP_STEPS = 30
SWEEP_REPS = 3

try:
    import NatronGui
    from PySide6.QtCore import QBuffer, QByteArray, QFile, QIODevice, QMetaObject, QPointF, QRectF, QSize, Qt, Q_ARG, Q_RETURN_ARG
    from PySide6.QtGui import QColor, QImage, QImageReader, QPainter
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def icon_scene_rect(graph, node):
        got = QMetaObject.invokeMethod(graph, "nodeShapeLayout", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        if not got or len(got) < 10 or not bool(got[5]):
            return None
        return QRectF(float(got[6]), float(got[7]), float(got[8]), float(got[9]))

    def stroke_width_for(logical_size):
        if logical_size <= 0 or logical_size >= STROKE_HOLD_SIZE:
            return STROKE_WIDTH
        return min(STROKE_MAX, STROKE_WIDTH * STROKE_HOLD_SIZE / logical_size)

    def reference_coverage(size, logical_size):
        """The icon's SVG rendered at size x size device pixels as a list of coverage values (0 to 1)."""
        data = QFile(SVG_RESOURCE)
        if not data.open(QIODevice.ReadOnly):
            return None
        stroke = ("%g" % stroke_width_for(logical_size)).encode()
        svg = bytes(data.readAll()).replace(b"currentColor", b"#ffffff").replace(b'stroke-width="2"', b'stroke-width="%s"' % stroke)
        image = QImage(size, size, QImage.Format_ARGB32_Premultiplied)
        image.fill(Qt.transparent)
        try:
            from PySide6.QtSvg import QSvgRenderer
            renderer = QSvgRenderer(QByteArray(svg))
            if not renderer.isValid():
                return None
            painter = QPainter(image)
            renderer.render(painter, QRectF(0, 0, size, size))
            painter.end()
        except ImportError:
            buf = QBuffer()
            buf.setData(QByteArray(svg))
            buf.open(QIODevice.ReadOnly)
            reader = QImageReader(buf, b"svg")
            reader.setScaledSize(QSize(size, size))
            image = reader.read()
            if image.isNull():
                return None
            image = image.convertToFormat(QImage.Format_ARGB32)
        peak = max(image.pixelColor(x, y).alphaF() for y in range(size) for x in range(size))
        if peak <= 0:
            return None
        return [image.pixelColor(x, y).alphaF() / peak for y in range(size) for x in range(size)]

    def grabbed_coverage(crop):
        """Per-pixel coverage of crop: the distance from its most common colour, relative to the largest one.
        Returns (coverage list, largest distance in colour levels)."""
        counts = {}
        colours = []
        for y in range(crop.height()):
            for x in range(crop.width()):
                c = crop.pixelColor(x, y)
                rgb = (c.red(), c.green(), c.blue())
                colours.append(rgb)
                counts[rgb] = counts.get(rgb, 0) + 1
        background = max(counts, key=counts.get)
        dist = [sum((a - b) ** 2 for a, b in zip(rgb, background)) ** 0.5 for rgb in colours]
        peak = max(dist)
        if peak <= 0:
            return [0.0] * len(dist), 0.0
        return [d / peak for d in dist], peak

    def mean_difference(a, b):
        return sum(abs(x - y) for x, y in zip(a, b)) / len(a)

    def stretched(coverage, size, to_size):
        """coverage (size x size) magnified to to_size x to_size with smooth scaling, as a stale icon is drawn."""
        image = QImage(size, size, QImage.Format_Grayscale8)
        for y in range(size):
            for x in range(size):
                v = int(round(coverage[y * size + x] * 255))
                image.setPixelColor(x, y, QColor(v, v, v))
        big = image.scaled(to_size, to_size, Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
        return [big.pixelColor(x, y).redF() for y in range(to_size) for x in range(to_size)]

    def cpp_round(v):
        """std::round, which paintIcon places the icon with: halves go away from zero, where round() goes to even."""
        return int(math.copysign(math.floor(abs(v) + 0.5), v))

    def icon_crop(graph, rect):
        """The grab of the graph's viewport and the icon's device rect within it as (x, y, size)."""
        QApplication.processEvents()
        image = graph.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        mapped = graph.viewportTransform().mapRect(rect)
        size = max(1, cpp_round(mapped.height() * ratio))
        x = cpp_round(mapped.left() * ratio)
        y = cpp_round(mapped.top() * ratio)
        return image, x, y, size

    def sweep_zooms():
        ratio = (SWEEP_ZOOM_MAX / SWEEP_ZOOM_MIN) ** (1.0 / (SWEEP_STEPS - 1))
        up = [SWEEP_ZOOM_MIN * ratio ** i for i in range(SWEEP_STEPS)]
        return up + up[-2::-1]

    def timed_sweep(graph, centre):
        start = time.perf_counter()
        for zoom in sweep_zooms():
            graph.resetTransform()
            graph.scale(zoom, zoom)
            graph.centerOn(centre)
            graph.viewport().repaint()
            QApplication.processEvents()
        return time.perf_counter() - start

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        gt.close_all_panels()
        graph = root_graph()
        _held.append(graph)

        svg_icons = QFile.exists(SVG_RESOURCE)
        report("NOTE %s icon is %s in this build" % (PLUGIN_ID, "an SVG" if svg_icons else "not an SVG"))

        first = app.createNode(PLUGIN_ID)
        require(first is not None, "create " + PLUGIN_ID, gt.plugin_problem(PLUGIN_ID))
        first.setPosition(0, 0)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        if svg_icons:
            gt.section("sharpness")
            rect = icon_scene_rect(graph, first)
            require(rect is not None, "%s shows a plug-in icon in the node graph" % PLUGIN_ID)
            for zoom in ZOOMS:
                graph.resetTransform()
                graph.scale(zoom, zoom)
                graph.centerOn(rect.center())
                graph.viewport().repaint()
                QApplication.processEvents()
                yield ("sleep", SETTLE_MS)

                rect = icon_scene_rect(graph, first)
                image, x, y, size = icon_crop(graph, rect)
                label = "zoom %g (icon %d px)" % (zoom, size)
                inside = x >= 0 and y >= 0 and x + size <= image.width() and y + size <= image.height()
                if not check(inside, label + ": the icon lies inside the grab"):
                    continue
                coverage, peak = grabbed_coverage(image.copy(x, y, size, size))
                if not check(peak >= MIN_INK_DISTANCE, label + ": the icon is drawn (peak colour distance %.0f)" % peak):
                    continue
                logical_size = int(round(rect.height()))
                reference = reference_coverage(size, logical_size)
                if not check(reference is not None, label + ": the SVG renders as a reference"):
                    continue
                difference = mean_difference(coverage, reference)
                check(difference <= MEAN_COVERAGE_TOLERANCE,
                      label + ": the drawn icon matches the SVG rendered at that size (mean coverage difference %.4f, tolerance %.2f)"
                      % (difference, MEAN_COVERAGE_TOLERANCE))
                if size > 40:
                    base = max(1, int(round(size / zoom)))
                    blurry = mean_difference(coverage, stretched(reference_coverage(base, logical_size), base, size))
                    report("NOTE %s: the same icon magnified from %d px differs by %.4f" % (label, base, blurry))
        else:
            report("NOTE sharpness checks skipped: no SVG icon in this build")

        gt.section("sweep")
        for i in range(1, SWEEP_NODES):
            node = app.createNode(PLUGIN_ID)
            require(node is not None, "create node %d" % i)
            node.setPosition((i % SWEEP_COLUMNS) * SWEEP_STEP_X, (i // SWEEP_COLUMNS) * SWEEP_STEP_Y)
            if i % 25 == 0:
                gt.close_all_panels()
                yield ("sleep", 1)
        gt.close_all_panels()
        count = len(app.getChildren())
        require(count == SWEEP_NODES, "the graph holds %d nodes (found %d)" % (SWEEP_NODES, count))

        rows = (SWEEP_NODES + SWEEP_COLUMNS - 1) // SWEEP_COLUMNS
        centre = QPointF((SWEEP_COLUMNS - 1) * SWEEP_STEP_X / 2.0, (rows - 1) * SWEEP_STEP_Y / 2.0)
        yield ("sleep", SETTLE_MS)

        timings = []
        for _rep in range(SWEEP_REPS):
            timings.append(timed_sweep(graph, centre))
            yield ("sleep", SETTLE_MS)
        timings_sorted = sorted(timings)
        median = timings_sorted[len(timings_sorted) // 2]
        report("NOTE RECORD zoom sweep, %d nodes, icons=%s: median %.3f s (runs %s)"
               % (SWEEP_NODES, "svg" if svg_icons else "png", median, ", ".join("%.3f" % t for t in timings)))
        check(median > 0, "the zoom sweep ran")
        baseline = os.environ.get("M1135_SWEEP_BASELINE_S")
        if baseline:
            limit = float(baseline) * (1.0 + SWEEP_TOLERANCE)
            check(median <= limit, "the zoom sweep is no slower than the baseline (median %.3f s, baseline %s s, limit %.3f s)"
                  % (median, baseline, limit))
        else:
            report("NOTE no M1135_SWEEP_BASELINE_S given: compare the median with a reference build by hand")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
