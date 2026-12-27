"""The Roto overlay draws the same pixels as before it was made fast, and a redraw with nothing
changed uploads no overlay buffer.

A grey Constant feeds a Roto node. Shapes at fixed canonical positions, viewer fitted:
a closed shape with feather, an open curve, two ellipses and 500 small squares for load. Four
states are grabbed from the viewer, one PNG each:

    m766-unselected-scale<S>.png       nothing selected
    m766-selected-points-scale<S>.png  an ellipse selected, one control point picked, its tangents showing
    m766-feather-hover-scale<S>.png    a second ellipse selected, the cursor on one of its feather bars
    m766-parked-scale<S>.png           the selection kept, the cursor parked away from every shape

<S> is QT_SCALE_FACTOR (1 when unset), so references of different scales do not collide.

The viewer's textures are set to 32-bit float: the 8-bit path dithers the displayed image with a
random start per row, so two runs differ by one code on a flat plate. Record the references with
this script too. Each grab waits for the viewer's stale-work corner dot to clear.

With M766_REFERENCE_DIR set, each grab is compared with the same-named PNG there and any differing
pixel fails the run. With it unset the script only writes the PNGs: that is the reference-recording
mode, run on the build to compare against.

Run in the natron-dev container:
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m766/out GUI_TEST_TIMEOUT=600 [M766_REFERENCE_DIR=build/m766/ref] \\
        Tests/gui/run-gui-test.sh Tests/gui/m766_roto_overlay_draw.py <AppImage or build/fast/App/Natron>'
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 600
SETTLE_MS = 500
RENDER_MS = 1500
SQUARE_COLUMNS = 25
SQUARE_ROWS = 20
SQUARE_SIZE = 14.0
HOVER_PIXELS = 14.0
TIME = 1.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = []
    state = {}
    SCALE = os.environ.get("QT_SCALE_FACTOR", "1").strip() or "1"
    REFERENCE_DIR = os.environ.get("M766_REFERENCE_DIR", "").strip()

    def hold(obj):
        held.append(obj)
        return obj

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def visible_viewer():
        for w in gt.widgets_of("ViewerGL"):
            try:
                if w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def roto_panel_open():
        for w in gt.widgets_of("RotoPanel"):
            try:
                if w.isVisible():
                    return True
            except RuntimeError:
                continue
        return False

    def mapping():
        value = state["gl"].property("natronCanonicalToWidget")
        if not value or len(value) != 4:
            return None
        m = tuple(float(v) for v in value)
        return m if m[2] != 0. and m[3] != 0. else None

    def uploads():
        value = state["gl"].property("natronOverlayUploads")
        return None if value is None else int(value)

    def stale_cue_visible():
        return bool(state["gl"].property("natronStaleCueVisible"))

    def redraw():
        state["gl"].repaint()
        QApplication.processEvents()

    def to_widget(x, y):
        ox, oy, sx, sy = mapping()
        return QPointF(ox + sx * x, oy + sy * y)

    def send_mouse(kind, pos, button, buttons):
        gl = state["gl"]
        QApplication.sendEvent(gl, QMouseEvent(kind, QPointF(pos), QPointF(gl.mapToGlobal(pos.toPoint())),
                                               button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def move_to(pos):
        send_mouse(QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)

    def click_at(pos):
        move_to(pos)
        send_mouse(QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def park_cursor():
        move_to(QPointF(4.0, state["gl"].height() - 4.0))

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible():
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    break
            except RuntimeError:
                continue
        QApplication.processEvents()

    def grab_viewer():
        w = state["gl"]
        QApplication.processEvents()
        origin = w.mapToGlobal(QPoint(0, 0))
        # A widget grab of the GL viewer can come out blank under llvmpipe; the screen is grabbed.
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), w.width(), w.height()).toImage()

    def differing_pixels(a, b):
        """(count, first (x, y) or None) of the pixels that differ; None if the sizes differ."""
        if a.size() != b.size():
            return None
        a = a.convertToFormat(QImage.Format_ARGB32)
        b = b.convertToFormat(QImage.Format_ARGB32)
        stride = a.bytesPerLine()
        rows_a, rows_b = bytes(a.constBits()), bytes(b.constBits())
        count, first = 0, None
        for y in range(a.height()):
            row_a = rows_a[y * stride:(y + 1) * stride]
            if row_a == rows_b[y * stride:(y + 1) * stride]:
                continue
            row_b = rows_b[y * stride:(y + 1) * stride]
            for x in range(a.width()):
                if row_a[4 * x:4 * x + 4] != row_b[4 * x:4 * x + 4]:
                    count += 1
                    if first is None:
                        first = (x, y)
        return count, first

    def capture(label):
        """Generator: the corner dot is drawn into the grab while the viewer is stale, so it waits for it to clear."""
        ok = yield ("until", lambda: not stale_cue_visible(), POLL_TIMEOUT_S)
        gt.require(ok, "%s: the stale-work cue is gone before the grab" % label)
        name = "m766-%s-scale%s.png" % (label, SCALE)
        image = grab_viewer()
        check(not stale_cue_visible(), "%s: the stale-work cue stayed hidden during the grab" % label)
        path = os.path.join(gt.OUT, name)
        check(image.save(path), "%s: wrote %s (%dx%d)" % (label, path, image.width(), image.height()))
        if not REFERENCE_DIR:
            return
        reference = QImage(os.path.join(REFERENCE_DIR, name))
        if reference.isNull():
            check(False, "%s: the reference %s exists in %s" % (label, name, REFERENCE_DIR))
            return
        result = differing_pixels(image, reference)
        if result is None:
            check(False, "%s: the grab is %dx%d, the reference %dx%d"
                  % (label, image.width(), image.height(), reference.width(), reference.height()))
            return
        count, first = result
        check(count == 0, "%s: no pixel differs from the reference (%d differ, first at %r)" % (label, count, first))

    def steady(label, park):
        """Checks that redraws with nothing changed upload nothing."""
        if park:
            park_cursor()
        redraw()
        first = uploads()
        redraw()
        redraw()
        second = uploads()
        check(second == first, "%s: redrawing with nothing changed uploads no overlay buffer (%r then %r)"
              % (label, first, second))

    def uploads_again(label, before):
        redraw()
        after = uploads()
        check(after is not None and after > before, "%s uploads the overlay buffer again (%r then %r)"
              % (label, before, after))

    def point_of(curve, index):
        values = curve.getControlPointPosition(index, TIME)
        return float(values[0]), float(values[1])

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("setup")
        report("NOTE QT_SCALE_FACTOR %s" % SCALE)
        if REFERENCE_DIR:
            report("NOTE comparing against the references in %s" % REFERENCE_DIR)
        else:
            report("NOTE M766_REFERENCE_DIR is unset: recording references only, nothing is compared")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        textures = NatronEngine.natron.getSettings().getParam("texturesBitDepth")
        gt.require(textures is not None, "the settings have a texturesBitDepth parameter")
        textures.set(1)
        check(textures.get() == 1, "the viewer textures are 32-bit float, which does not dither")
        bg = app.createNode("Constant")
        gt.require(bg is not None, "create a Constant", gt.plugin_problem("Constant"))
        bg.getParam("color").set(0.5, 0.5, 0.5, 1.0)
        # While the Roto's panel is open the dope sheet rebuilds the rows of every shape on each
        # shape created, so the shapes are all made before the panel opens.
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        roto = app.createNode("Roto", -1, None, props)
        gt.require(roto is not None, "create a Roto", gt.plugin_problem("Roto"))
        bg.setPosition(0, 0)
        roto.setPosition(0, 150)
        viewer.setPosition(0, 300)
        gt.require(roto.connectInput(0, bg), "the Constant feeds the Roto")
        context = hold(roto.getRotoContext())
        gt.require(context is not None, "the Roto has a roto context")

        gt.section("scene")
        closed = hold(context.createBezier(100.0, 700.0, TIME))
        for x, y in ((400.0, 700.0), (400.0, 1000.0), (100.0, 1000.0)):
            closed.addControlPoint(x, y)
        closed.setCurveFinished(True)
        closed.setFeatherDistance(30.0, TIME)
        open_curve = hold(context.createBezier(500.0, 700.0, TIME))
        for x, y in ((600.0, 1000.0), (700.0, 720.0), (800.0, 1000.0)):
            open_curve.addControlPoint(x, y)
        picked_centre = (1400.0, 850.0)
        hovered_centre = (1000.0, 850.0)
        picked = hold(context.createEllipse(picked_centre[0], picked_centre[1], 220.0, True, TIME))
        hovered = hold(context.createEllipse(hovered_centre[0], hovered_centre[1], 220.0, True, TIME))
        gt.require(picked is not None and hovered is not None, "created the ellipses")
        made = 0
        for i in range(SQUARE_COLUMNS * SQUARE_ROWS):
            square = hold(context.createRectangle(60.0 + 70.0 * (i % SQUARE_COLUMNS),
                                                  30.0 + 28.0 * (i // SQUARE_COLUMNS), SQUARE_SIZE, TIME))
            if square is not None:
                made += 1
        gt.require(made == SQUARE_COLUMNS * SQUARE_ROWS, "created %d squares" % made)
        gt.require(viewer.connectInput(0, roto), "the Roto feeds the viewer")
        graphs = gt.widgets_of("NodeGraph")
        gt.require(len(graphs) > 0, "the node graph exists")
        app.selectNode(roto, True)
        # The slot does not need the graph on screen, so any NodeGraph will do.
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", roto_panel_open, POLL_TIMEOUT_S)
        gt.require(ok, "the Roto's settings panel is open")
        ok = yield ("until", lambda: visible_viewer() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        ok = yield from gt.wait_viewer_interface(roto, POLL_TIMEOUT_S)
        gt.require(ok, "the Roto's viewer interface is up")
        state["gl"] = visible_viewer()
        ok = yield ("until", lambda: mapping() is not None, POLL_TIMEOUT_S)
        gt.require(ok, "the viewer publishes natronCanonicalToWidget")
        gt.require(uploads() is not None, "the viewer publishes natronOverlayUploads")
        yield ("sleep", RENDER_MS)
        fit_viewer()
        yield ("sleep", RENDER_MS)
        first = mapping()
        yield ("sleep", SETTLE_MS)
        gt.require(mapping() == first, "the fitted viewer's mapping is stable")
        check(state["gl"].width() > 0 and state["gl"].height() > 0, "the viewer is %dx%d"
              % (state["gl"].width(), state["gl"].height()))

        gt.section("unselected")
        park_cursor()
        yield ("sleep", SETTLE_MS)
        steady("unselected", True)
        yield from capture("unselected")

        gt.section("selected-points")
        point = point_of(picked, 0)
        before = uploads()
        click_at(to_widget(*point))
        yield ("sleep", SETTLE_MS)
        click_at(to_widget(*point))
        yield ("sleep", SETTLE_MS)
        uploads_again("selecting an ellipse and one of its points", before)
        steady("selected points", True)
        yield from capture("selected-points")

        gt.section("feather-hover")
        point = point_of(hovered, 0)
        before = uploads()
        click_at(to_widget(*point))
        yield ("sleep", SETTLE_MS)
        uploads_again("selecting the second ellipse", before)
        opposite = point_of(hovered, 2)
        dx, dy = opposite[0] - hovered_centre[0], opposite[1] - hovered_centre[1]
        length = math.hypot(dx, dy)
        gt.require(length > 0.0, "the second ellipse's point 2 is off its centre")
        ox, oy, sx, sy = mapping()
        reach = HOVER_PIXELS / abs(sx)
        target = to_widget(opposite[0] + dx / length * reach, opposite[1] + dy / length * reach)
        before = uploads()
        move_to(target)
        yield ("sleep", SETTLE_MS)
        uploads_again("hovering a feather bar", before)
        steady("feather hover", False)
        yield from capture("feather-hover")

        gt.section("parked")
        before = uploads()
        park_cursor()
        yield ("sleep", SETTLE_MS)
        uploads_again("moving the cursor off the feather bar", before)
        steady("parked", True)
        yield from capture("parked")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
