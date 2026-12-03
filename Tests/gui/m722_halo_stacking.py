"""The selection halo of a node draws under the pipes and their nubs, in both the normal and the
low-detail graph drawing. A Constant, a Grade and a Blur are chained vertically; the Grade is
selected, so its halo is opaque white and its input pipe runs through the halo band above the body.
The viewport is grabbed and the row of pixels inside that band is read: the pipe must show over the
white halo, and the halo must show beside it and along the body's left edge. Moving the node moves
the halo with it and deleting the node removes it. Driven by Tests/gui/run-gui-test.sh.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m722-halo/out GUI_TEST_TIMEOUT=240 \
        Tests/gui/run-gui-test.sh Tests/gui/m722_halo_stacking.py <AppImage or build/fast/App/Natron>'

The halo reaches 5 scene units outside the body. The main window must be active, or the press that
selects the node is dropped.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
CHAIN = ("Constant", "Grade", "Blur")
SPACING = 200.0
HALO_OFFSET = 5.0
FULL_DETAIL_SCALE = 3.0
LOW_DETAIL_SCALE = 0.25
WHITE_MIN = 235
PIPE_MIN_DISTANCE = 60

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QColor, QMouseEvent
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

    def build_chain():
        nodes = []
        for i, plugin in enumerate(CHAIN):
            node = app.createNode(plugin, -1, None)
            gt.require(node is not None, "create " + plugin, gt.plugin_problem(plugin))
            node.setPosition(0, i * SPACING)
            if nodes:
                gt.require(node.connectInput(0, nodes[-1]), "connect %s to %s" % (node.getScriptName(),
                                                                                  nodes[-1].getScriptName()))
            nodes.append(node)
        return nodes

    def frame(graph, node, scale):
        x, y = node.getPosition()
        w, h = node.getSize()
        graph.resetTransform()
        graph.scale(scale, scale)
        graph.centerOn(x + w / 2.0, y + h / 2.0)
        QApplication.processEvents()

    def click(graph, scene_pos):
        pos = QPointF(graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1])))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(QEvent.MouseButtonPress, pos, Qt.LeftButton,
                                                             Qt.LeftButton, Qt.NoModifier))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(QEvent.MouseButtonRelease, pos, Qt.LeftButton,
                                                             Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def left_edge_point(node):
        x, y = node.getPosition()
        _w, h = node.getSize()
        return x + 8.0, y + h / 2.0

    def selected_names():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def is_white(c):
        return min(c.red(), c.green(), c.blue()) >= WHITE_MIN

    def is_pipe(c):
        return max(abs(c.red() - 255), abs(c.green() - 255), abs(c.blue() - 255)) >= PIPE_MIN_DISTANCE

    def grab_view(graph):
        QApplication.processEvents()
        return graph.viewport().grab().toImage()

    def view_pixel(graph, image, scene_x, scene_y):
        """The colour under a scene point, or None when it lies outside the grab."""
        p = graph.mapFromScene(QPointF(scene_x, scene_y))
        ratio = image.devicePixelRatio()
        x = int(round(p.x() * ratio))
        y = int(round(p.y() * ratio))
        if x < 0 or y < 0 or x >= image.width() or y >= image.height():
            return None
        return QColor(image.pixel(x, y))

    def band_row(graph, node, offset_from_top):
        """The colours along a row across the node's width, offset_from_top scene units above the
        body, one per view pixel."""
        x, y = node.getPosition()
        w, _h = node.getSize()
        image = grab_view(graph)
        scale = abs(graph.transform().m11())
        colours = []
        steps = max(1, int(w * scale))
        for i in range(steps + 1):
            c = view_pixel(graph, image, x + (w * i) / float(steps), y - offset_from_top)
            if c is not None:
                colours.append(c)
        return colours

    def check_stacking(label, graph, node, offset_from_top):
        row = band_row(graph, node, offset_from_top)
        gt.require(len(row) > 0, "%s: the halo band is inside the grab" % label)
        pipe = [c for c in row if is_pipe(c)]
        white = [c for c in row if is_white(c)]
        check(len(pipe) > 0, "%s: the pipe or its nub shows over the halo (%d of %d pixels)" % (label, len(pipe), len(row)))
        check(len(white) > 0, "%s: the halo shows beside the pipe (%d of %d pixels)" % (label, len(white), len(row)))

        x, y = node.getPosition()
        _w, h = node.getSize()
        image = grab_view(graph)
        side = view_pixel(graph, image, x - HALO_OFFSET / 2.0, y + h / 2.0)
        check(side is not None and is_white(side),
              "%s: the halo shows along the body's left edge (%s)" % (label, side.name() if side else None))

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the root node graph is up")
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active")
        gt.close_all_panels()

        nodes = build_chain()
        target = nodes[1]
        graph = root_graph()

        gt.section("full detail")
        frame(graph, target, FULL_DETAIL_SCALE)
        click(graph, left_edge_point(target))
        yield ("sleep", 300)
        check(selected_names() == [target.getScriptName()],
              "a click selects the Grade only (got %r)" % selected_names())
        check_stacking("full detail", graph, target, HALO_OFFSET / 2.0)
        gt.shot("m722_halo_full_detail.png")

        gt.section("move")
        x0, y0 = target.getPosition()
        target.setPosition(x0 + 40.0, y0)
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)
        x1, _y1 = target.getPosition()
        _w, h = target.getSize()
        image = grab_view(graph)
        moved = view_pixel(graph, image, x1 - HALO_OFFSET / 2.0, y0 + h / 2.0)
        check(moved is not None and is_white(moved), "the halo followed the node to its new position")
        gt.shot("m722_halo_moved.png")
        target.setPosition(x0, y0)
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)

        gt.section("low detail")
        frame(graph, target, LOW_DETAIL_SCALE)
        yield ("sleep", 500)
        check_stacking("low detail", graph, target, HALO_OFFSET / 2.0)
        gt.shot("m722_halo_low_detail.png")

        gt.section("delete")
        frame(graph, target, FULL_DETAIL_SCALE)
        yield ("sleep", 300)
        x, y = target.getPosition()
        w, _h = target.getSize()
        target.destroy()
        QApplication.processEvents()
        yield ("sleep", 400)
        image = grab_view(graph)
        gone = view_pixel(graph, image, x + w / 4.0, y - HALO_OFFSET / 2.0)
        check(gone is None or not is_white(gone), "deleting the node removed its halo")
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
