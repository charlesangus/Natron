"""A GUI test of the node graph's hover cursor, click-to-select in a multi-selection and the viewer
number keys with several nodes selected. It is driven by Tests/gui/run-gui-test.sh, not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/m869-gui/out GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/m869_node_graph_hover_click.py <AppImage or build/fast/App/Natron>
Output: m869-crosshair-over-node-*.png and m869-crosshair-over-pipe-*.png (the graph around the
nodes). Root-window grabs under Xvfb leave the pointer out, so each file name carries the hovered
viewport point instead.

Sections:
  hover-cursor   the viewport shows the crosshair over a node, over a pipe (at its middle and a
                 quarter of the way along) and over empty canvas, the closed hand while a node is
                 dragged and the crosshair again once it is released over the node;
  click-select   a click (press and release, no move) on one of three selected nodes leaves only it
                 selected;
  drag-selection pressing one of three selected nodes and dragging it 20 px moves all three by the
                 same amount and keeps them selected;
  click-wobble   a click that moves the pointer a couple of pixels, short of the drag distance,
                 still leaves only the clicked node selected and moves nothing;
  shift-click    a Shift-click on one of three selected nodes removes only it from the selection;
  ctrl-click     a Ctrl-click on one of three selected nodes keeps all three selected and opens the
                 clicked node's panel;
  double-click   a double-click on one of three selected nodes leaves only it selected and opens
                 its panel;
  backdrop-click a click on a backdrop's header, with the backdrop and two nodes selected, leaves
                 only the backdrop selected;
  viewer-key     with Constant -> Blur -> Grade and a lone Constant selected, "1" pipes Grade into
                 the Viewer: Blur sits lowest but has Grade downstream, and Grade is lower than
                 the lone Constant. With the Viewer selected as well Grade is still piped; with
                 only the Viewer selected "1" leaves the pipe alone; Shift+2 pipes Grade into input
                 2 and makes it the active B input.

Mouse events are synthetic QMouseEvents sent to the NodeGraph's viewport; the key goes through
QTest, which runs the shortcut step a plain sendEvent skips. The main window must be active before
any press: QGraphicsItem::isActive() is false in an inactive window, so a press would miss the node.
Before every hover the graph's cursor is set to the forbidden sign, so a crosshair afterwards is the
hover's doing.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 280
SETTLE_MS = 300
ACTIVATE_TIMEOUT_S = 10.0
ZOOM = 1.5
DRAG_STEPS = 4
DRAG_PX = 20.0
# Viewport pixels a wobbling click moves, short of QApplication::startDragDistance().
WOBBLE_PX = (2, 1)
PANEL_TIMEOUT_S = 10.0
KEY_TIMEOUT_S = 10.0
# How far, in scene units below a backdrop's top edge, a click lands in its header.
BACKDROP_HEADER_DY = 8.0
# How far, in viewport pixels, a dragged node may land from where the pointer took it.
DRAG_TOLERANCE_PX = 4.0
# How far, in scene units, the nodes of one selection may move differently.
SAME_MOVE_TOLERANCE = 0.5
# How far, in scene units, a hovered pipe point may be from the pipe drawn there.
PIPE_TOLERANCE = 2.0
# QGraphicsLineItem::Type, which every pipe is.
LINE_ITEM_TYPE = 6
# Edge::kHiddenByPreviewDataKey: set on a pipe a drag preview draws in place of.
HIDDEN_BY_PREVIEW_DATA_KEY = 1
VIEWER = "Viewer"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, QRectF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow

    import graph_frame_util as gfu
    import guitest as gt
    from guitest import check, report

    try:
        from PySide6.QtTest import QTest
    except ImportError:
        QTest = None

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def root_graph():
        found = [g for g in gt.widgets_of("NodeGraph") if g.objectName() == "" and g.isVisible()]
        return found[-1] if found else None

    def create(plugin_id, x, y):
        """Makes plugin_id with nothing selected, so it is not connected to anything."""
        app.clearSelection()
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def destroy_viewers():
        for v in [n for n in app.getChildren() if n.getPluginID() == VIEWER]:
            v.destroy()
        QApplication.processEvents()

    def viewers():
        return [n for n in app.getChildren() if n.getPluginID() == VIEWER]

    def box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def centre(node):
        x, y, w, h = box(node)
        return (x + w / 2.0, y + h / 2.0)

    def name(node):
        return node.getScriptName() if node is not None else None

    def activate_main_window():
        win = main_window()
        if win is None:
            return False
        win.activateWindow()
        win.raise_()
        deadline = time.time() + ACTIVATE_TIMEOUT_S
        while not win.isActiveWindow() and time.time() < deadline:
            QApplication.processEvents()
            time.sleep(0.02)
        return win.isActiveWindow()

    def focus_graph():
        graph = root_graph()
        if graph is None or not activate_main_window():
            return False
        graph.setFocus(Qt.OtherFocusReason)
        vp = graph.viewport()
        QCursor.setPos(vp.mapToGlobal(vp.rect().center()))
        QApplication.processEvents()
        return True

    def send_mouse(graph, etype, scene_pos, button, buttons, modifiers=Qt.NoModifier):
        p = graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1]))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(p), button, buttons, modifiers))
        QApplication.processEvents()

    def shown_cursor(graph):
        """The cursor the viewport shows: its own, or the graph's when it has none of its own."""
        return graph.viewport().cursor().shape()

    def hover(graph, scene_pos):
        """Moves the mouse over scene_pos with no button down and returns the cursor shown."""
        graph.setCursor(QCursor(Qt.ForbiddenCursor))
        QApplication.processEvents()
        send_mouse(graph, QEvent.MouseMove, scene_pos, Qt.NoButton, Qt.NoButton)
        return shown_cursor(graph)

    def click(graph, node, modifiers=Qt.NoModifier):
        pos = centre(node)
        send_mouse(graph, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        send_mouse(graph, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)

    def drag(graph, node, dx_px, dy_px, during=None):
        """Drags node by (dx_px, dy_px) viewport pixels; during(graph) runs before the release and its
        result is returned. Returns (result, release point in scene coordinates)."""
        start = centre(node)
        p0 = graph.mapFromScene(QPointF(start[0], start[1]))
        send_mouse(graph, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        end = start
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            q = graph.mapToScene(int(round(p0.x() + dx_px * f)), int(round(p0.y() + dy_px * f)))
            end = (q.x(), q.y())
            send_mouse(graph, QEvent.MouseMove, end, Qt.NoButton, Qt.LeftButton)
        result = during(graph) if during is not None else None
        send_mouse(graph, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        return result, end

    def click_at(graph, scene_pos, modifiers=Qt.NoModifier):
        send_mouse(graph, QEvent.MouseButtonPress, scene_pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        send_mouse(graph, QEvent.MouseButtonRelease, scene_pos, Qt.LeftButton, Qt.NoButton, modifiers)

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

    def select(nodes):
        app.clearSelection()
        for n in nodes:
            app.selectNode(n, False)
        QApplication.processEvents()

    def selected(nodes):
        return [name(n) for n in nodes if n.isNodeSelected()]

    def drawn_pipes(graph):
        """(p1, p2) in scene coordinates for every pipe drawn in the graph."""
        out = []
        for it in list(graph.items()):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible() or it.data(HIDDEN_BY_PREVIEW_DATA_KEY):
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                out.append(((p1.x(), p1.y()), (p2.x(), p2.y())))
            except RuntimeError:
                continue
        return out

    def distance_to_segment(p, a, b):
        ax, ay = a
        bx, by = b
        vx, vy = bx - ax, by - ay
        length2 = vx * vx + vy * vy
        t = 0.0 if length2 == 0.0 else max(0.0, min(1.0, ((p[0] - ax) * vx + (p[1] - ay) * vy) / length2))
        cx, cy = ax + t * vx, ay + t * vy
        return ((p[0] - cx) ** 2 + (p[1] - cy) ** 2) ** 0.5

    def on_a_pipe(graph, p):
        return any(distance_to_segment(p, a, b) <= PIPE_TOLERANCE for a, b in drawn_pipes(graph))

    def in_open_area(graph, p):
        return gfu.open_area_of(graph, QRectF(p[0] - 1.0, p[1] - 1.0, 2.0, 2.0)) is not None

    def viewport_point(graph, p):
        q = graph.mapFromScene(QPointF(p[0], p[1]))
        return q.x(), q.y()

    def save_hover_shot(graph, nodes, prefix, p):
        """Saves the graph around nodes with the pointer put over p; the file name carries p in
        viewport pixels, since the grab leaves the pointer out."""
        x, y = viewport_point(graph, p)
        QCursor.setPos(graph.viewport().mapToGlobal(graph.mapFromScene(QPointF(p[0], p[1]))))
        shape = hover(graph, p)
        check(shape == Qt.CrossCursor, "%s: the crosshair is shown for the screenshot (got %r)" % (prefix, shape))
        gfu.save_nodes(graph, nodes, "%s-at-%d-%d.png" % (prefix, x, y))
        report("NOTE %s: the screen grab leaves the pointer out; the crosshair is at viewport (%d, %d)"
               % (prefix, x, y))

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the root node graph is up")
        gt.require(QTest is not None, "PySide6.QtTest is importable")
        gt.close_all_panels()
        gt.require(activate_main_window(), "the main window is active",
                   "QGraphicsItem::isActive() is false in an inactive window, so a press misses the node")
        destroy_viewers()
        yield ("sleep", SETTLE_MS)
        graph = root_graph()
        gt.require(graph is not None, "a visible root node graph")

        gt.section("hover-cursor")
        top = create("Constant", 0, 0)
        bottom = create("Blur", 0, 300)
        tx, ty, tw, th = box(top)
        bx, by, bw, bh = box(bottom)
        bottom.setPosition(tx + tw / 2.0 - bw / 2.0, by)
        bottom.connectInput(0, top)
        yield ("sleep", SETTLE_MS)
        gt.require(name(bottom.getInput(0)) == name(top), "hover: %s feeds %s" % (name(top), name(bottom)))
        app.clearSelection()
        gfu.frame(graph, [top, bottom], ZOOM)
        yield ("sleep", SETTLE_MS)
        tx, ty, tw, th = box(top)
        bx, by, bw, bh = box(bottom)
        pipe_x = tx + tw / 2.0
        gap_top, gap_bottom = ty + th, by
        pipe_mid = (pipe_x, (gap_top + gap_bottom) / 2.0)
        pipe_quarter = (pipe_x, gap_top + (gap_bottom - gap_top) * 0.25)
        empty = (tx + tw * 2.5, (gap_top + gap_bottom) / 2.0)
        node_point = centre(top)
        report("NOTE hover: drawn pipes %r" % (drawn_pipes(graph),))
        gt.require(on_a_pipe(graph, pipe_mid), "hover: a pipe is drawn through the gap's middle %r" % (pipe_mid,))
        gt.require(on_a_pipe(graph, pipe_quarter), "hover: a pipe is drawn through %r" % (pipe_quarter,))
        gt.require(not on_a_pipe(graph, empty), "hover: no pipe is drawn through the empty point %r" % (empty,))
        for label, p in (("node", node_point), ("pipe middle", pipe_mid), ("pipe quarter", pipe_quarter),
                         ("empty canvas", empty)):
            gt.require(in_open_area(graph, p), "hover: the %s point is in view and clear of the navigator" % label)
            shape = hover(graph, p)
            check(shape == Qt.CrossCursor, "hover: the cursor over the %s is the crosshair (got %r)" % (label, shape))

        save_hover_shot(graph, [top, bottom], "m869-crosshair-over-node", node_point)
        save_hover_shot(graph, [top, bottom], "m869-crosshair-over-pipe", pipe_mid)

        before = box(top)
        during, end = drag(graph, top, 80.0, 0.0, during=shown_cursor)
        check(during == Qt.ClosedHandCursor, "hover: the cursor while dragging a node is the closed hand (got %r)"
              % during)
        after_release = shown_cursor(graph)
        moved = box(top)
        check(abs(moved[0] - before[0]) > 1.0, "hover: the dragged node moved (x %r -> %r)" % (before[0], moved[0]))
        x, y, w, h = moved
        check(x <= end[0] <= x + w and y <= end[1] <= y + h,
              "hover: the drag was released over the node (release %r, node %r)" % (end, moved))
        check(after_release == Qt.CrossCursor, "hover: the cursor right after the release over the node is the "
              "crosshair (got %r)" % after_release)
        shape = hover(graph, end)
        check(shape == Qt.CrossCursor, "hover: the next move over the released node shows the crosshair (got %r)"
              % shape)

        gt.section("click-select")
        trio = [create("Blur", 1000 + 200 * i, 0) for i in range(3)]
        yield ("sleep", SETTLE_MS)
        gfu.frame(graph, trio, ZOOM)
        gt.require(activate_main_window(), "click: the main window is active")
        select(trio)
        gt.require(len(selected(trio)) == 3, "click: three nodes start selected", repr(selected(trio)))
        positions = [box(n)[0:2] for n in trio]
        click(graph, trio[1])
        yield ("sleep", SETTLE_MS)
        check(selected(trio) == [name(trio[1])], "click: only the clicked %s stays selected (got %r)"
              % (name(trio[1]), selected(trio)))
        check([box(n)[0:2] for n in trio] == positions, "click: no node moved")

        gt.section("drag-selection")
        select(trio)
        gt.require(len(selected(trio)) == 3, "drag: three nodes start selected", repr(selected(trio)))
        positions = [box(n)[0:2] for n in trio]
        drag(graph, trio[1], DRAG_PX, DRAG_PX)
        yield ("sleep", SETTLE_MS)
        deltas = [(box(n)[0] - p[0], box(n)[1] - p[1]) for n, p in zip(trio, positions)]
        report("NOTE drag: scene deltas %r at zoom %g" % (deltas, graph.transform().m11()))
        scale = graph.transform().m11()
        dx, dy = deltas[1]
        check(abs(dx * scale - DRAG_PX) <= DRAG_TOLERANCE_PX and abs(dy * scale - DRAG_PX) <= DRAG_TOLERANCE_PX,
              "drag: the pressed node moved about %g px each way (%.1f, %.1f px)" % (DRAG_PX, dx * scale, dy * scale))
        check(all(abs(d[0] - dx) <= SAME_MOVE_TOLERANCE and abs(d[1] - dy) <= SAME_MOVE_TOLERANCE for d in deltas),
              "drag: all three nodes moved by the same amount (%r)" % (deltas,))
        check(len(selected(trio)) == 3, "drag: all three stay selected (got %r)" % (selected(trio),))

        gt.section("shift-click")
        select(trio)
        gt.require(len(selected(trio)) == 3, "shift: three nodes start selected", repr(selected(trio)))
        click(graph, trio[2], Qt.ShiftModifier)
        yield ("sleep", SETTLE_MS)
        check(selected(trio) == [name(trio[0]), name(trio[1])], "shift: Shift-click removed only %s (got %r)"
              % (name(trio[2]), selected(trio)))

        gt.section("click-wobble")
        select(trio)
        gt.require(len(selected(trio)) == 3, "wobble: three nodes start selected", repr(selected(trio)))
        positions = [box(n)[0:2] for n in trio]
        start = centre(trio[0])
        p0 = graph.mapFromScene(QPointF(start[0], start[1]))
        q = graph.mapToScene(p0.x() + WOBBLE_PX[0], p0.y() + WOBBLE_PX[1])
        send_mouse(graph, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        send_mouse(graph, QEvent.MouseMove, (q.x(), q.y()), Qt.NoButton, Qt.LeftButton)
        send_mouse(graph, QEvent.MouseButtonRelease, (q.x(), q.y()), Qt.LeftButton, Qt.NoButton)
        check(selected(trio) == [name(trio[0])], "wobble: a click moving %r px leaves only %s selected (got %r)"
              % (WOBBLE_PX, name(trio[0]), selected(trio)))
        check([box(n)[0:2] for n in trio] == positions, "wobble: no node moved (%r -> %r)"
              % (positions, [box(n)[0:2] for n in trio]))

        gt.section("ctrl-click")
        gt.close_all_panels()
        ok = yield ("until", lambda: panel_of(trio[0]) is None, PANEL_TIMEOUT_S)
        gt.require(ok, "ctrl: %s's panel starts closed" % name(trio[0]))
        select(trio)
        gt.require(len(selected(trio)) == 3, "ctrl: three nodes start selected", repr(selected(trio)))
        click(graph, trio[0], Qt.ControlModifier)
        check(len(selected(trio)) == 3, "ctrl: a Ctrl-click keeps all three selected (got %r)" % (selected(trio),))
        ok = yield ("until", lambda: panel_of(trio[0]) is not None, PANEL_TIMEOUT_S)
        check(ok, "ctrl: the Ctrl-click opened %s's panel" % name(trio[0]))

        gt.section("double-click")
        gt.close_all_panels()
        ok = yield ("until", lambda: panel_of(trio[2]) is None, PANEL_TIMEOUT_S)
        gt.require(ok, "double: %s's panel starts closed" % name(trio[2]))
        gt.require(activate_main_window(), "double: the main window is active")
        select(trio)
        gt.require(len(selected(trio)) == 3, "double: three nodes start selected", repr(selected(trio)))
        pos = centre(trio[2])
        send_mouse(graph, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(graph, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        send_mouse(graph, QEvent.MouseButtonDblClick, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(graph, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        check(selected(trio) == [name(trio[2])], "double: only the double-clicked %s stays selected (got %r)"
              % (name(trio[2]), selected(trio)))
        ok = yield ("until", lambda: panel_of(trio[2]) is not None, PANEL_TIMEOUT_S)
        check(ok, "double: the double-click opened %s's panel" % name(trio[2]))
        gt.close_all_panels()

        gt.section("backdrop-click")
        bd = create("Backdrop", 1000, 600)
        bd.setSize(300, 200)
        pair = [create("Blur", 1400, 650), create("Blur", 1600, 650)]
        group = [bd] + pair
        gfu.frame(graph, group, ZOOM)
        bx, by, bw, bh = box(bd)
        header = (bx + bw / 2.0, by + BACKDROP_HEADER_DY)
        ok = yield ("until", lambda: in_open_area(graph, header), KEY_TIMEOUT_S)
        gt.require(ok, "backdrop: the backdrop header %r is in view and clear of the navigator" % (header,))
        gt.require(activate_main_window(), "backdrop: the main window is active")
        select(group)
        gt.require(len(selected(group)) == 3, "backdrop: the backdrop and two nodes start selected",
                   repr(selected(group)))
        click_at(graph, header)
        check(selected(group) == [name(bd)], "backdrop: a click on the header leaves only %s selected (got %r)"
              % (name(bd), selected(group)))

        gt.section("viewer-key")
        destroy_viewers()
        viewer = create(VIEWER, 2000, 700)
        head = create("Constant", 2000, 0)
        blur = create("Blur", 2000, 400)
        grade = create("Grade", 2300, 200)
        side = create("Constant", 2600, 0)
        blur.connectInput(0, head)
        grade.connectInput(0, blur)
        yield ("sleep", SETTLE_MS)
        gt.require(name(grade.getInput(0)) == name(blur) and name(blur.getInput(0)) == name(head),
                   "keys: Constant -> Blur -> Grade is connected")
        gt.require(len(viewers()) == 1, "keys: the root graph holds one Viewer", repr([name(v) for v in viewers()]))
        four = [head, blur, grade, side]
        gfu.frame(graph, four, ZOOM)
        select(four)
        gt.require(len(selected(four)) == 4, "keys: the four nodes are selected", repr(selected(four)))
        gt.require(focus_graph(), "keys: the root graph is shown and focused in an active window")
        QTest.keyClick(root_graph(), Qt.Key_1)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check(len(viewers()) == 1, "keys: no Viewer was made (got %d)" % len(viewers()))
        got = name(viewer.getInput(0))
        check(got == name(grade), "keys: the Viewer's input 1 is %s (got %r)" % (name(grade), got))

        viewer.disconnectInput(0)
        ok = yield ("until", lambda: viewer.getInput(0) is None, KEY_TIMEOUT_S)
        gt.require(ok, "keys: the Viewer's input 1 is disconnected")
        select(four + [viewer])
        gt.require(len(selected(four + [viewer])) == 5, "keys: the four nodes and the Viewer are selected",
                   repr(selected(four + [viewer])))
        gt.require(focus_graph(), "keys: the root graph is focused again")
        QTest.keyClick(root_graph(), Qt.Key_1)
        ok = yield ("until", lambda: name(viewer.getInput(0)) == name(grade), KEY_TIMEOUT_S)
        check(ok, "keys: with the Viewer selected too, '1' still pipes %s (got %r)"
              % (name(grade), name(viewer.getInput(0))))

        before = name(viewer.getInput(0))
        select([viewer])
        gt.require(selected([viewer] + four) == [name(viewer)], "keys: only the Viewer is selected",
                   repr(selected([viewer] + four)))
        gt.require(focus_graph(), "keys: the root graph is focused for the Viewer-only press")
        QTest.keyClick(root_graph(), Qt.Key_1)
        QApplication.processEvents()
        # Nothing is expected to happen, so there is no state to wait for.
        yield ("sleep", SETTLE_MS)
        check(name(viewer.getInput(0)) == before, "keys: with only the Viewer selected '1' leaves input 1 as %r "
              "(got %r)" % (before, name(viewer.getInput(0))))
        check(len(viewers()) == 1, "keys: the Viewer-only press made no Viewer (got %d)" % len(viewers()))

        select(four)
        gt.require(len(selected(four)) == 4, "keys: the four nodes are selected for Shift+2", repr(selected(four)))
        gt.require(focus_graph(), "keys: the root graph is focused for Shift+2")
        QTest.keyClick(root_graph(), Qt.Key_2, Qt.ShiftModifier)
        ok = yield ("until", lambda: name(viewer.getInput(1)) == name(grade), KEY_TIMEOUT_S)
        check(ok, "keys: Shift+2 pipes %s into input 2 (got %r)" % (name(grade), name(viewer.getInput(1))))
        b_input = viewer.getParam("bInput").get()
        check(b_input == 1, "keys: Shift+2 makes input 2 the active B input (got %r)" % (b_input,))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
