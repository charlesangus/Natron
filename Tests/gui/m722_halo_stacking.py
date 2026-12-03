"""The selection halo of a node draws under the pipes and their nubs, in both the normal and the
low-detail graph drawing. A Grade stands alone and is selected, so its halo is opaque white. A
Constant above it feeds a Blur below it, and that pipe runs straight down through the Grade's top
halo band and on under its body. Neither end of the pipe is selected, so it keeps its own colour
instead of the white that pipes of a selected node take. The viewport is grabbed and the rows of the
top halo band are read: in every row where the halo shows on either side of the pipe, the pipe must
show over it. With the halo above the pipes, those rows are white straight across. The halo must also
show along the body's left edge. Moving the node moves the halo with it and deleting the node
removes it, and so do undoing and redoing the delete. A coloured Backdrop keeps its halo beside its
left edge without washing out its body or its name band. Driven by Tests/gui/run-gui-test.sh.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m722-halo/out GUI_TEST_TIMEOUT=240 \
        Tests/gui/run-gui-test.sh Tests/gui/m722_halo_stacking.py <AppImage or build/fast/App/Natron>'

The halo reaches 5 scene units outside the body. The graph switches to its low level of detail once
the application font would be drawn under 4 px tall, so the low-detail pass runs just below that
zoom, where the halo is about one pixel wide. Whether that pixel survives the body's outline depends
on where the body's edges fall inside a pixel, so the node is nudged to put them a fixed fraction
into one. The main window must be active, or the press that selects the node is dropped.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
HALO_OFFSET = 5.0
FULL_DETAIL_SCALE = 3.0
LOW_DETAIL_FACTOR = 0.95
LOW_DETAIL_TEXT_HEIGHT_PX = 4.0
LOW_DETAIL_EDGE_FRACTION = 0.15
TARGET_POS = (0.0, 200.0)
SOURCE_Y = 0.0
SINK_Y = 400.0
PIPE_AT = 0.2
BAND_END = 0.35
WHITE_MIN = 235
COLOUR_TOLERANCE = 24
BACKDROP_POS = (-700.0, 0.0)
BACKDROP_SIZE = (300.0, 200.0)
BACKDROP_COLOUR = (0.1, 0.8, 0.1)
BACKDROP_FULL_SCALE = 1.5
GREEN_MARGIN = 15
BAND_WHITE_MAX = 0.5
POLL_TIMEOUT_S = 10.0

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QColor, QFontMetrics, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(220, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
        return graphs[0] if graphs else None

    def create(plugin, centre_x, y):
        app.clearSelection()
        node = app.createNode(plugin, -1, None)
        gt.require(node is not None, "create " + plugin, gt.plugin_problem(plugin))
        w, _h = node.getSize()
        node.setPosition(centre_x - w / 2.0, y)
        return node

    def build_graph():
        app.clearSelection()
        target = app.createNode("Grade", -1, None)
        gt.require(target is not None, "create Grade", gt.plugin_problem("Grade"))
        target.setPosition(TARGET_POS[0], TARGET_POS[1])
        w, _h = target.getSize()
        pipe_x = TARGET_POS[0] + PIPE_AT * w
        source = create("Constant", pipe_x, SOURCE_Y)
        sink = create("Blur", pipe_x, SINK_Y)
        gt.require(sink.connectInput(0, source), "connect %s to %s" % (sink.getScriptName(), source.getScriptName()))
        gt.require(target.getInput(0) is None, "the Grade has no input, so no pipe of its own crosses the band")
        app.clearSelection()
        return target

    def frame(graph, node, scale):
        x, y = node.getPosition()
        w, h = node.getSize()
        graph.resetTransform()
        graph.scale(scale, scale)
        graph.centerOn(x + w / 2.0, y + h / 2.0)
        graph.viewport().update()
        QApplication.processEvents()

    def click(graph, scene_pos):
        pos = QPointF(graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1])))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(QEvent.MouseButtonPress, pos, Qt.LeftButton,
                                                             Qt.LeftButton, Qt.NoModifier))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(QEvent.MouseButtonRelease, pos, Qt.LeftButton,
                                                             Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def selected_names():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def distance(a, b):
        return max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue()))

    def is_white(c):
        return c is not None and min(c.red(), c.green(), c.blue()) >= WHITE_MIN

    def grab_view(graph):
        QApplication.processEvents()
        return graph.viewport().grab().toImage()

    def device_scale(graph, image):
        return abs(graph.transform().m11()) * image.devicePixelRatio()

    def to_device(graph, image, scene_x, scene_y):
        """Where a scene point falls in the grab, in fractional image pixels."""
        p = graph.viewportTransform().map(QPointF(scene_x, scene_y))
        ratio = image.devicePixelRatio()
        return p.x() * ratio, p.y() * ratio

    def pixel(image, x, y):
        if x < 0 or y < 0 or x >= image.width() or y >= image.height():
            return None
        return QColor(image.pixel(x, y))

    def align_edges(graph, node, fraction):
        """Moves node by under a pixel so that its left and top edges fall fraction into a pixel."""
        image = grab_view(graph)
        s = device_scale(graph, image)
        x, y = node.getPosition()
        left, top = to_device(graph, image, x, y)
        dx = ((fraction - (left - math.floor(left))) % 1.0) / s
        dy = ((fraction - (top - math.floor(top))) % 1.0) / s
        node.setPosition(x + dx, y + dy)
        QApplication.processEvents()

    def find_pipe(image, row, first, last):
        """The columns of row, between first and last, that differ from the background at first, and
        the pipe colour at their middle."""
        background = pixel(image, first, row)
        if background is None:
            return [], None
        cols = [c for c in range(first, last + 1)
                if pixel(image, c, row) is not None and distance(pixel(image, c, row), background) > COLOUR_TOLERANCE]
        if not cols:
            return [], None
        return cols, pixel(image, cols[len(cols) // 2], row)

    def check_stacking(label, graph, node):
        image = grab_view(graph)
        s = device_scale(graph, image)
        x, y = node.getPosition()
        w, h = node.getSize()
        left, top = to_device(graph, image, x, y)
        halo_px = HALO_OFFSET * s
        first = int(math.ceil(left))
        last = int(math.floor(left + BAND_END * w * s))
        gt.report("NOTE %s: %.3f px per unit, body at (%.2f, %.2f), halo band %.2f px" % (label, s, left, top, halo_px))

        reference_row = int(math.floor(top - halo_px - max(4.0, 10.0 * s)))
        pipe_cols, pipe_colour = find_pipe(image, reference_row, first, last)
        gt.require(len(pipe_cols) > 0, "%s: the unrelated pipe is drawn above the halo band (row %d)" % (label, reference_row))
        check(not is_white(pipe_colour),
              "%s: the unrelated pipe keeps its own colour (%s), unlike the white halo" % (label, pipe_colour.name()))
        lo = min(pipe_cols) - 1
        hi = max(pipe_cols) + 1

        halo_rows = 0
        covered_rows = 0
        for row in range(int(math.floor(top - halo_px)), int(math.floor(top)) + 1):
            beside = [c for c in list(range(first, lo)) + list(range(hi + 1, last + 1)) if is_white(pixel(image, c, row))]
            if not beside:
                continue
            halo_rows += 1
            halo_colour = pixel(image, beside[0], row)
            under = [pixel(image, c, row) for c in range(lo, hi + 1)]
            # At the low level of detail the pipe lets about a sixth of what is under it through, so
            # over the white halo it is lighter than over the background it was sampled on; the
            # order shows in whether it is nearer its own colour than the halo's.
            if any(c is not None and distance(c, pipe_colour) < distance(c, halo_colour) for c in under):
                covered_rows += 1
        check(halo_rows > 0, "%s: the halo shows beside the pipe (%d rows of the top band)" % (label, halo_rows))
        check(halo_rows > 0 and covered_rows == halo_rows,
              "%s: the pipe shows over the halo (%d of %d halo rows)" % (label, covered_rows, halo_rows))

        row = int(math.floor(top + h * s / 2.0))
        side = [c for c in range(int(math.floor(left - halo_px)), int(math.floor(left)) + 1) if is_white(pixel(image, c, row))]
        check(len(side) > 0, "%s: the halo shows along the body's left edge (%d pixels)" % (label, len(side)))

    def halo_beside_left_edge(graph, node):
        x, y = node.getPosition()
        _w, h = node.getSize()
        return halo_beside_rect_left(graph, x, y, h)

    def halo_beside_rect_left(graph, x, y, h):
        image = grab_view(graph)
        s = device_scale(graph, image)
        left, top = to_device(graph, image, x, y)
        row = int(math.floor(top + h * s / 2.0))
        return any(is_white(pixel(image, c, row)) for c in range(int(math.floor(left - HALO_OFFSET * s)), int(math.floor(left)) + 1))

    def is_green(c):
        return c is not None and not is_white(c) and c.green() - max(c.red(), c.blue()) >= GREEN_MARGIN

    def white_at(graph, scene_x, scene_y):
        image = grab_view(graph)
        px, py = to_device(graph, image, scene_x, scene_y)
        return is_white(pixel(image, int(px), int(py)))

    def check_backdrop(label, graph, backdrop):
        image = grab_view(graph)
        x, y = backdrop.getPosition()
        w, h = backdrop.getSize()
        check(halo_beside_rect_left(graph, x, y, h), "%s: the halo shows beside the backdrop's left edge" % label)
        for fx, fy in ((0.25, 0.6), (0.75, 0.6), (0.5, 0.85)):
            px, py = to_device(graph, image, x + fx * w, y + fy * h)
            c = pixel(image, int(px), int(py))
            check(is_green(c), "%s: the body shows the backdrop colour at (%.2f, %.2f) (%s)"
                  % (label, fx, fy, c.name() if c is not None else None))
        _px, py = to_device(graph, image, x, y + 0.05 * h)
        cols = range(int(to_device(graph, image, x + 0.05 * w, y)[0]), int(to_device(graph, image, x + 0.95 * w, y)[0]) + 1)
        whites = sum(1 for c in cols if is_white(pixel(image, c, int(py))))
        fraction = float(whites) / max(1, len(cols))
        check(fraction < BAND_WHITE_MAX, "%s: the name band is not mostly white (%.2f white)" % (label, fraction))

    def edit_action(prefix):
        win = main_window()
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is None or not act.text().replace("&", "").lower().startswith("edit"):
                continue
            for a in menu.actions():
                if a.text().replace("&", "").lower().startswith(prefix) and a.isEnabled():
                    a.trigger()
                    QApplication.processEvents()
                    return True
        return False

    def send_backspace(widget):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, Qt.Key_Backspace, Qt.NoModifier))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, Qt.Key_Backspace, Qt.NoModifier))
        QApplication.processEvents()

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the root node graph is up")
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active")
        gt.close_all_panels()

        target = build_graph()
        graph = root_graph()

        gt.section("full detail")
        frame(graph, target, FULL_DETAIL_SCALE)
        x, y = target.getPosition()
        _w, h = target.getSize()
        click(graph, (x + 8.0, y + h / 2.0))
        yield ("sleep", 300)
        check(selected_names() == [target.getScriptName()],
              "a click selects the Grade only (got %r)" % selected_names())
        check_stacking("full detail", graph, target)
        gt.shot("m722_halo_full_detail.png")

        gt.section("move")
        x0, y0 = target.getPosition()
        target.setPosition(x0 + 40.0, y0)
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)
        check(halo_beside_left_edge(graph, target), "the halo followed the node to its new position")
        gt.shot("m722_halo_moved.png")
        target.setPosition(x0, y0)
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)

        gt.section("low detail")
        switch_zoom = LOW_DETAIL_TEXT_HEIGHT_PX / QFontMetrics(QApplication.font()).height()
        gt.report("NOTE low detail: the low level of detail starts below zoom %.3f" % switch_zoom)
        frame(graph, target, switch_zoom * LOW_DETAIL_FACTOR)
        yield ("sleep", 300)
        align_edges(graph, target, LOW_DETAIL_EDGE_FRACTION)
        yield ("sleep", 500)
        check_stacking("low detail", graph, target)
        gt.shot("m722_halo_low_detail.png")

        gt.section("backdrop")
        backdrop = app.createNode("Backdrop", -1, None)
        gt.require(backdrop is not None, "create Backdrop", gt.plugin_problem("Backdrop"))
        backdrop.setPosition(BACKDROP_POS[0], BACKDROP_POS[1])
        backdrop.setSize(BACKDROP_SIZE[0], BACKDROP_SIZE[1])
        backdrop.setColor(BACKDROP_COLOUR[0], BACKDROP_COLOUR[1], BACKDROP_COLOUR[2])
        gt.close_all_panels()
        app.selectNode(backdrop, True)
        QApplication.processEvents()
        frame(graph, backdrop, BACKDROP_FULL_SCALE)
        yield ("sleep", 400)
        check(selected_names() == [backdrop.getScriptName()],
              "only the backdrop is selected (got %r)" % selected_names())
        check_backdrop("backdrop full detail", graph, backdrop)
        gt.shot("m722_halo_backdrop_full_detail.png")
        frame(graph, backdrop, switch_zoom * LOW_DETAIL_FACTOR)
        yield ("sleep", 300)
        align_edges(graph, backdrop, LOW_DETAIL_EDGE_FRACTION)
        yield ("sleep", 500)
        check_backdrop("backdrop low detail", graph, backdrop)
        gt.shot("m722_halo_backdrop_low_detail.png")

        gt.section("delete")
        app.selectNode(target, True)
        QApplication.processEvents()
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)
        x, y = target.getPosition()
        w, h = target.getSize()
        name = target.getScriptName()
        probe = (x + 0.75 * w, y - HALO_OFFSET / 2.0)
        check(white_at(graph, probe[0], probe[1]), "the halo shows at the probe before the delete")
        send_backspace(graph)
        ok = yield ("until", lambda: app.getNode(name) is None, POLL_TIMEOUT_S)
        check(ok, "Backspace in the graph deleted " + name)
        yield ("sleep", 400)
        check(not white_at(graph, probe[0], probe[1]), "the halo is hidden after the delete")
        check(not halo_beside_rect_left(graph, x, y, h), "no halo beside the left edge after the delete")

        gt.require(edit_action("undo"), "Edit > Undo is enabled after the delete")
        ok = yield ("until", lambda: app.getNode(name) is not None, POLL_TIMEOUT_S)
        gt.require(ok, "undo brought " + name + " back")
        yield ("sleep", 400)
        check(selected_names() == [], "the restored node is not selected (got %r)" % selected_names())
        check(not white_at(graph, probe[0], probe[1]), "no halo at the probe after the undo")
        app.selectNode(app.getNode(name), True)
        QApplication.processEvents()
        yield ("sleep", 400)
        check(white_at(graph, probe[0], probe[1]), "selecting the restored node shows its halo at the probe")
        check(halo_beside_rect_left(graph, x, y, h), "selecting the restored node shows its halo beside the left edge")

        gt.require(edit_action("redo"), "Edit > Redo is enabled after the undo")
        ok = yield ("until", lambda: app.getNode(name) is None, POLL_TIMEOUT_S)
        check(ok, "redo deleted " + name + " again")
        yield ("sleep", 400)
        check(not white_at(graph, probe[0], probe[1]), "the halo is hidden after the redo")

        gt.require(edit_action("undo"), "Edit > Undo is enabled after the redo")
        ok = yield ("until", lambda: app.getNode(name) is not None, POLL_TIMEOUT_S)
        gt.require(ok, "the second undo brought " + name + " back")
        target = app.getNode(name)
        app.selectNode(target, True)
        QApplication.processEvents()
        yield ("sleep", 400)

        gt.section("destroy")
        check(white_at(graph, probe[0], probe[1]), "the halo shows at the probe before destroy()")
        target.destroy()
        QApplication.processEvents()
        yield ("sleep", 400)
        image = grab_view(graph)
        px, py = to_device(graph, image, probe[0], probe[1])
        check(not is_white(pixel(image, int(px), int(py))), "deleting the node removed its halo")
        gt.shot("m722_halo_deleted.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
