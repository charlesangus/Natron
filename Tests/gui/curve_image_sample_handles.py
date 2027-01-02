"""GUI check of an Image Sample's viewer handles: inside a Curve Network, with its panel open while
the viewer shows its source and its Sample page is the current one, Pixel mode shows a point handle for pixel and Region mode a rectangle
for bottomLeft and size; dragging each moves its knob by the distance the pen travelled.

The source is a red Constant, so its frame's on-screen span gives the mapping from canonical to
viewer-widget coordinates, which Python has no direct access to.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    NATRON_GUI_TEST_OUT=build/m490-shots GUI_TEST_TIMEOUT=200 \
        Tests/gui/run-gui-test.sh Tests/gui/curve_image_sample_handles.py build/fast/App/Natron
Screenshots: curve-image-sample-handles-<pixel|region>.png (the viewer with the handle drawn).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 180
SETTLE_MS = 400
RENDER_MS = 1500
PLUGIN_CONSTANT = "Constant"
PLUGIN_NETWORK = "CurveNetwork"
PLUGIN_SAMPLE = "curve_ImageSample"
MODE_PIXEL = 0
MODE_REGION = 1
# The Viewer defaults to the ACES 2.0 SDR view, which desaturates the red; pick the plain view.
VIEW_NAME = "Un-tone-mapped"
RED = (0.8, 0.1, 0.1, 1.0)
# Pen travel per drag, in viewer-widget pixels (y down).
PIXEL_DRAG = (40, -30)
CORNER_DRAG = (-30, 25)
# Rounding to the screen pixel plus a pixel of span measurement error, in screen pixels.
TOL_PX = 2.5

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Q_ARG, QMetaObject, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def visible_of(name):
        return [w for w in gt.widgets_of(name) if w.isVisible()]

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def widget_shot(widget, name):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height())
        path = os.path.join(gt.OUT, name + ".png")
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def send_mouse(widget, etype, pos, button, buttons):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), QPointF(widget.mapToGlobal(pos.toPoint())),
                                                   button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def drag(widget, start, end, steps=6):
        start, end = QPointF(start), QPointF(end)
        send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            send_mouse(widget, QEvent.MouseMove, start + (end - start) * (i / float(steps)), Qt.NoButton,
                       Qt.LeftButton)
        send_mouse(widget, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def is_red(c):
        return c.red() > c.green() + 60 and c.red() > c.blue() + 60

    def red_span(gl):
        """(x0, y0, x1, y1) of the red pixels in gl's coordinates, from a screen grab, or None."""
        origin = gl.mapToGlobal(QPoint(0, 0))
        img = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()
        xs, ys = [], []
        for y in range(img.height()):
            for x in range(0, img.width(), 2):
                if is_red(img.pixelColor(x, y)):
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return min(xs), min(ys), max(xs) + 1, max(ys) + 1

    _held = []

    def choose_view():
        for w in gt.widgets_of("ComboBox"):
            try:
                if not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
                if VIEW_NAME in items:
                    _held.append(w)
                    QMetaObject.invokeMethod(w, "setCurrentIndex", Q_ARG(int, items.index(VIEW_NAME)))
                    QApplication.processEvents()
                    return str(w.property("natronCurrentText")) == VIEW_NAME
            except RuntimeError:
                continue
        return False

    def show_sample_page():
        """Makes Sample the current page of the visible panel that has the Source and Sample pages."""
        for tabs in QApplication.allWidgets():
            try:
                if not isinstance(tabs, QTabWidget) or not tabs.isVisible():
                    continue
                labels = [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]
                if "Source" in labels and "Sample" in labels:
                    tabs.setCurrentIndex(labels.index("Sample"))
                    QApplication.processEvents()
                    return tabs.currentIndex() == labels.index("Sample")
            except RuntimeError:
                continue
        return False

    def pair(node, name):
        p = node.getParam(name)
        return p.getValue(0), p.getValue(1)

    def steps():
        ok = yield ("until", lambda: bool(visible_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        gt.close_all_panels()

        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        plate = app.createNode(PLUGIN_CONSTANT)
        require(plate is not None, "create a Constant", gt.plugin_problem(PLUGIN_CONSTANT))
        plate.setScriptName("Plate")
        plate.getParam("color").set(*RED)
        rod = plate.getRegionOfDefinition(1, 0)
        fw, fh = rod.x2 - rod.x1, rod.y2 - rod.y1
        require(fw > 0 and fh > 0, "the Constant has a frame (%r x %r)" % (fw, fh))

        network = app.createNode(PLUGIN_NETWORK)
        require(network is not None, "create a Curve Network", gt.plugin_problem(PLUGIN_NETWORK))
        # The handles are drawn only while the settings panel is open.
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        sample = app.createNode(PLUGIN_SAMPLE, -1, network, props)
        require(sample is not None, "create an Image Sample in the network", gt.plugin_problem(PLUGIN_SAMPLE))
        sample.getParam("source").setValue("Plate")
        sample.getParam("bottomLeft").set(rod.x1 + 0.25 * fw, rod.y1 + 0.25 * fh)
        sample.getParam("size").set(0.5 * fw, 0.5 * fh)
        sample.getParam("pixel").set(rod.x1 + 0.4 * fw, rod.y1 + 0.6 * fh)

        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, plate), "the Viewer shows the Constant")
        yield ("sleep", RENDER_MS)

        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield from gt.wait_viewer_interface(sample)
        require(ok, "the Image Sample's viewer interface is up")
        # A host handle is drawn and takes the pen only while its knob's page is the panel's current one.
        require(show_sample_page(), "the Image Sample's panel is open on its Sample page")
        check(choose_view(), "the viewer's View menu is set to " + VIEW_NAME)
        yield ("sleep", RENDER_MS)
        gl = visible_of("ViewerGL")[0] if visible_of("ViewerGL") else None
        require(gl is not None, "the viewer is visible")
        span = red_span(gl)
        require(span is not None, "the Constant's frame is on screen")
        sx0, sy0, sx1, sy1 = span
        units_x, units_y = fw / float(sx1 - sx0), fh / float(sy1 - sy0)
        report("NOTE frame %r on screen at %r: %.3f x %.3f canonical units per pixel" % ((fw, fh), span, units_x, units_y))

        def to_screen(p):
            return QPointF(sx0 + (p[0] - rod.x1) / units_x, sy1 - (p[1] - rod.y1) / units_y)

        def moved_by(before, after, d):
            want = (before[0] + d[0] * units_x, before[1] - d[1] * units_y)
            return want, abs(after[0] - want[0]) <= TOL_PX * units_x and abs(after[1] - want[1]) <= TOL_PX * units_y

        # Pixel mode: the point handle moves pixel, and the rectangle is gone.
        sample.getParam("mode").setValue(MODE_PIXEL)
        yield ("sleep", SETTLE_MS)
        widget_shot(gl, "curve-image-sample-handles-pixel")
        before, region_before = pair(sample, "pixel"), pair(sample, "bottomLeft")
        start = to_screen(before)
        drag(gl, start, start + QPointF(*PIXEL_DRAG))
        yield ("sleep", SETTLE_MS)
        after = pair(sample, "pixel")
        want, ok = moved_by(before, after, PIXEL_DRAG)
        report("NOTE pixel %r -> %r, wanted %r" % (before, after, want))
        check(ok, "dragging the pixel handle moves pixel by the pen's travel (%r -> %r, wanted %r)" % (before, after, want))
        check(pair(sample, "bottomLeft") == region_before, "dragging the pixel handle leaves bottomLeft alone")

        start = to_screen(region_before)
        drag(gl, start, start + QPointF(*CORNER_DRAG))
        yield ("sleep", SETTLE_MS)
        check(pair(sample, "bottomLeft") == region_before,
              "in Pixel mode the region's corner has no handle (%r -> %r)" % (region_before, pair(sample, "bottomLeft")))

        # Region mode: the rectangle's corner moves bottomLeft, and the point is gone.
        sample.getParam("mode").setValue(MODE_REGION)
        yield ("sleep", SETTLE_MS)
        widget_shot(gl, "curve-image-sample-handles-region")
        before, pixel_before = pair(sample, "bottomLeft"), pair(sample, "pixel")
        start = to_screen(before)
        drag(gl, start, start + QPointF(*CORNER_DRAG))
        yield ("sleep", SETTLE_MS)
        after = pair(sample, "bottomLeft")
        want, ok = moved_by(before, after, CORNER_DRAG)
        report("NOTE bottomLeft %r -> %r, wanted %r (size %r)" % (before, after, want, pair(sample, "size")))
        check(ok, "dragging the region's corner moves bottomLeft by the pen's travel (%r -> %r, wanted %r)" % (before, after, want))

        start = to_screen(pixel_before)
        drag(gl, start, start + QPointF(*PIXEL_DRAG))
        yield ("sleep", SETTLE_MS)
        check(pair(sample, "pixel") == pixel_before,
              "in Region mode the pixel has no handle (%r -> %r)" % (pixel_before, pair(sample, "pixel")))
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
