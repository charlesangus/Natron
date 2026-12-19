"""A GUI test of the connection cycle after a plain classic connect: a node's output stub dropped
on a node body, or a picked-up pipe's arrowhead moved onto one, connects the node's preferred input
and lets Shift+wheel and Up/Down move the connection among that input and the node's free inputs
the source can feed. Occupied inputs are never offered, so other connections stay put. One undo
restores the graph from before the drop, Escape reverts it, and a click ends the cycle keeping the
connection. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m491-gui/connection_cycle GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/connection_cycle.py <AppImage or build/fast/App/Natron>'

Cases: (a) Constant -> RotoPaint (Bg), a second Constant's output stub dropped on RotoPaint's body:
fed on a free input, Bg offered no halo, Shift+wheel up wraps to Vectors with Bg unchanged, Down and
Up wrap between the first and last candidates; (b) one undo restores the graph from before the drop,
redo replays Vectors; (c) Escape reverts the drop; (d) a click ends the cycle, after which Shift+wheel
moves nothing; (e) a Constant -> Blur pipe's arrowhead picked up and clicked onto RotoPaint: the Blur
loses its input, the cycle reaches Vectors, and one undo restores Constant -> Blur.

Shots: connection_cycle_mid.png (RotoPaint's offered inputs highlighted, the drop on Vectors).

Edges carry item data: 2 "classicEdge", 3 the highlight ("halo", "dimmed" or ""), 4 the input
number (-1 for an output stub), 5 the owning node's fully qualified name.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 280
SETTLE_MS = 500
DRAG_STEPS = 8
# Between a top node's bottom and the node below's top, in scene units.
GAP = 200.0
# Between the columns of nodes, in scene units.
COLUMN = 300.0
ORIGIN = (3000.0, 0.0)
# RotoPaint.cpp ROTOPAINT_VECTORS_INPUT_INDEX; input 0 is Bg.
BG = 0
VECTORS = 11
# Below a node's bottom edge, on its output stub drawn straight down.
OUTPUT_STUB_PRESS = 6.0
WHEEL_NOTCH = 120

try:
    import faulthandler

    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent, QWheelEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), button, buttons, modifiers))
        QApplication.processEvents()

    def drag(widget, start, end):
        """Drags from start to end and releases there with no modifier."""
        start, end = QPointF(start), QPointF(end)
        send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            send_mouse(widget, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
        QCursor.setPos(widget.mapToGlobal(end.toPoint()))
        QApplication.processEvents()
        send_mouse(widget, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def click(widget, pos):
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def take_python_errors():
        """What Python wrote to stderr since the last call: the GUI session's stderr catcher, which
        also takes exceptions raised in Qt slots."""
        catcher = getattr(sys.modules.get("__main__"), "catchErr", None)
        text = getattr(catcher, "value", "") if catcher is not None else ""
        if text:
            catcher.value = ""
        return text or ""

    def check_no_python_errors(case):
        errors = take_python_errors()
        check(not errors, "%s: no Python error (got %r)" % (case, errors))

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def centre(node):
        x, y, w, h = box(node)
        return (x + w / 2.0, y + h / 2.0)

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def name_of(node):
        return "none" if node is None else node.getScriptName()

    def below(top, bottom_id):
        """A bottom_id node centred under top, a long vertical pipe's length below it."""
        tx, ty, tw, th = box(top)
        bottom = create(bottom_id, tx, ty)
        bw = box(bottom)[2]
        bottom.setPosition(tx + tw / 2.0 - bw / 2.0, ty + th + GAP)
        return bottom

    def show(graph, nodes):
        xs = [box(n)[0] for n in nodes] + [box(n)[0] + box(n)[2] for n in nodes]
        ys = [box(n)[1] for n in nodes] + [box(n)[1] + box(n)[3] for n in nodes]
        graph.resetTransform()
        for _ in range(3):
            QApplication.processEvents()
            graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

    def to_vp(graph, scene_pt):
        return QPointF(graph.mapFromScene(QPointF(scene_pt[0], scene_pt[1])))

    def edge_items(graph, node):
        """The classic edges of node, by input number (-1 for its output stub)."""
        full = node.getScriptName()
        found = {}
        for item in graph.scene().items():
            if item.data(2) == "classicEdge" and item.data(5) == full:
                found[int(item.data(4))] = item
        return found

    def highlight_of(graph, node, input_nb):
        item = edge_items(graph, node).get(input_nb)
        return (item.data(3) or "") if item is not None else None

    def lit_edges(graph):
        """Every classic edge in the graph with a halo or dimmed, as (node, input, state)."""
        lit = []
        for item in graph.scene().items():
            if item.data(2) == "classicEdge" and item.data(3) in ("halo", "dimmed"):
                lit.append((item.data(5), int(item.data(4)), item.data(3)))
        return lit

    def connected_input(node, source):
        """The input numbers of node that source feeds."""
        return [i for i in range(node.getMaxInputCount()) if same(node.getInput(i), source)]

    def edit_menu_action(prefix):
        win = sg.main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def trigger_edit(prefix):
        action = edit_menu_action(prefix)
        require(action is not None and action.isEnabled(), "an enabled %s action is in the Edit menu" % prefix)
        report("NOTE %s" % action.text())
        action.trigger()
        QApplication.processEvents()

    def key(graph, k):
        sg.key_click(graph, k)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def wheel(graph, notches, modifiers=Qt.ShiftModifier):
        """Turns the wheel over the graph's middle; positive notches scroll up."""
        vp = graph.viewport()
        pos = QPointF(vp.rect().center())
        glob = QPointF(vp.mapToGlobal(pos.toPoint()))
        QApplication.sendEvent(vp, QWheelEvent(pos, glob, QPoint(0, 0), QPoint(0, notches * WHEEL_NOTCH),
                                               Qt.NoButton, modifiers, Qt.NoScrollPhase, False))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def drop_stub(graph, source, target):
        """Drags source's output stub onto target's body; returns the inputs of target it feeds."""
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        require(edge_items(graph, source).get(-1) is not None, "%s shows an output stub" % name_of(source))
        x, y, w, h = box(source)
        drag(graph.viewport(), to_vp(graph, (x + w / 2.0, y + h + OUTPUT_STUB_PRESS)), to_vp(graph, centre(target)))
        yield ("sleep", SETTLE_MS)
        return connected_input(target, source)

    def steps():
        ok = yield ("until", lambda: sg.root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        gt.section("(a) build")
        bg = create("Constant", ORIGIN[0], ORIGIN[1])
        roto = below(bg, "RotoPaint")
        require(roto.getMaxInputCount() > VECTORS, "RotoPaint has a Vectors input (%d inputs)" % roto.getMaxInputCount())
        require(roto.connectInput(BG, bg), "connect Constant -> RotoPaint's Bg")
        extra = create("Constant", ORIGIN[0] + COLUMN, ORIGIN[1])
        graph = sg.root_graph()
        app.clearSelection()
        show(graph, [bg, roto, extra])
        yield ("sleep", SETTLE_MS)
        take_python_errors()

        gt.section("(a) drop an output stub on RotoPaint and cycle")
        fed = yield from drop_stub(graph, extra, roto)
        require(len(fed) == 1, "the dropped Constant feeds one RotoPaint input (got %r)" % fed)
        first = fed[0]
        report("NOTE the drop connected input %d" % first)
        check(first != VECTORS, "the drop connects the preferred input, not Vectors")
        check(highlight_of(graph, roto, VECTORS) == "halo", "the free Vectors input has a halo (got %r)" % highlight_of(graph, roto, VECTORS))
        if first != BG:
            check(same(roto.getInput(BG), bg), "the drop leaves Bg on the first Constant (got %s)" % name_of(roto.getInput(BG)))
            check(highlight_of(graph, roto, BG) != "halo", "the occupied Bg is not offered (got %r)" % highlight_of(graph, roto, BG))

        yield from wheel(graph, 1)
        check(connected_input(roto, extra) == [VECTORS], "Shift+wheel up wraps to Vectors (got %r)" % connected_input(roto, extra))
        check(same(roto.getInput(BG), bg), "on Vectors, Bg holds the first Constant (got %s)" % name_of(roto.getInput(BG)))
        check(connected_input(roto, bg) == [BG], "the first Constant feeds Bg only (got %r)" % connected_input(roto, bg))
        check(highlight_of(graph, roto, first) == "halo", "the highlights stay mid-cycle")
        gt.shot("connection_cycle_mid.png")
        yield from key(graph, Qt.Key_Down)
        check(connected_input(roto, extra) == [first], "Down wraps from Vectors to input %d (got %r)" % (first, connected_input(roto, extra)))
        yield from key(graph, Qt.Key_Up)
        check(connected_input(roto, extra) == [VECTORS], "Up wraps back to Vectors (got %r)" % connected_input(roto, extra))
        check(same(roto.getInput(BG), bg), "cycling leaves Bg on the first Constant")
        check_no_python_errors("(a)")

        gt.section("(b) one undo step")
        trigger_edit("undo")
        ok = yield ("until", lambda: not connected_input(roto, extra), POLL_TIMEOUT_S)
        check(ok, "one undo disconnects the dropped Constant (got %r)" % connected_input(roto, extra))
        check(same(roto.getInput(BG), bg) and connected_input(roto, bg) == [BG], "one undo leaves Constant -> Bg only")
        check(not lit_edges(graph), "undo leaves no highlight (got %r)" % lit_edges(graph))
        trigger_edit("redo")
        ok = yield ("until", lambda: bool(connected_input(roto, extra)), POLL_TIMEOUT_S)
        check(ok and connected_input(roto, extra) == [VECTORS], "redo replays Vectors (got %r)" % connected_input(roto, extra))
        check(same(roto.getInput(BG), bg), "redo leaves Bg on the first Constant")
        trigger_edit("undo")
        ok = yield ("until", lambda: not connected_input(roto, extra), POLL_TIMEOUT_S)
        check(ok, "undo disconnects the dropped Constant again")
        check_no_python_errors("(b)")

        gt.section("(c) Escape reverts the drop")
        fed = yield from drop_stub(graph, extra, roto)
        check(fed == [first], "the second drop connects input %d again (got %r)" % (first, fed))
        yield from wheel(graph, 1)
        check(connected_input(roto, extra) == [VECTORS], "(c) Shift+wheel up reaches Vectors (got %r)" % connected_input(roto, extra))
        yield from key(graph, Qt.Key_Escape)
        ok = yield ("until", lambda: not connected_input(roto, extra), POLL_TIMEOUT_S)
        check(ok, "Escape disconnects the dropped Constant (got %r)" % connected_input(roto, extra))
        check(same(roto.getInput(BG), bg) and connected_input(roto, bg) == [BG], "Escape leaves Constant -> Bg only")
        check(not lit_edges(graph), "Escape leaves no highlight (got %r)" % lit_edges(graph))
        redo = edit_menu_action("redo")
        check(redo is None or not redo.isEnabled() or "connect" not in redo.text().lower(),
              "Escape leaves no connection to redo (got %r)" % (redo.text() if redo is not None else None))
        redo = None
        check_no_python_errors("(c)")

        gt.section("(d) a click ends the cycle")
        fed = yield from drop_stub(graph, extra, roto)
        check(fed == [first], "the third drop connects input %d (got %r)" % (first, fed))
        yield from wheel(graph, 1)
        check(connected_input(roto, extra) == [VECTORS], "(d) Shift+wheel up reaches Vectors (got %r)" % connected_input(roto, extra))
        x, y, w, h = box(extra)
        click(graph.viewport(), to_vp(graph, (x + w + COLUMN, y - GAP / 2.0)))
        yield ("sleep", SETTLE_MS)
        check(connected_input(roto, extra) == [VECTORS], "a click keeps Vectors (got %r)" % connected_input(roto, extra))
        check(not lit_edges(graph), "a click clears the highlights (got %r)" % lit_edges(graph))
        yield from wheel(graph, 1)
        check(connected_input(roto, extra) == [VECTORS], "Shift+wheel after a click moves nothing (got %r)" % connected_input(roto, extra))
        yield from key(graph, Qt.Key_Down)
        check(connected_input(roto, extra) == [VECTORS], "Down after a click moves nothing (got %r)" % connected_input(roto, extra))
        show(graph, [bg, roto, extra])
        trigger_edit("undo")
        ok = yield ("until", lambda: not connected_input(roto, extra), POLL_TIMEOUT_S)
        check(ok, "(d) undo disconnects the dropped Constant")
        check_no_python_errors("(d)")

        gt.section("(e) an arrowhead moved onto RotoPaint")
        mover = create("Constant", ORIGIN[0] + 2 * COLUMN, ORIGIN[1])
        blur = below(mover, "Blur")
        require(blur.connectInput(0, mover), "connect Constant -> Blur")
        app.clearSelection()
        show(graph, [bg, roto, extra, mover, blur])
        yield ("sleep", SETTLE_MS)
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        mx, my, mw, mh = box(mover)
        bx, by, bw, bh = box(blur)
        near_head = (mx + mw / 2.0, by - GAP / 5.0)
        click(graph.viewport(), to_vp(graph, near_head))
        yield ("sleep", SETTLE_MS)
        check(same(blur.getInput(0), mover), "holding the picked-up arrowhead leaves Constant -> Blur")
        target = to_vp(graph, centre(roto))
        send_mouse(graph.viewport(), QEvent.MouseMove, target, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        click(graph.viewport(), target)
        yield ("sleep", SETTLE_MS)
        moved = connected_input(roto, mover)
        check(len(moved) == 1, "the arrowhead's Constant feeds one RotoPaint input (got %r)" % moved)
        check(blur.getInput(0) is None, "the Blur loses its input (got %s)" % name_of(blur.getInput(0)))
        check(highlight_of(graph, roto, VECTORS) == "halo", "(e) the free Vectors input has a halo (got %r)" % highlight_of(graph, roto, VECTORS))
        yield from wheel(graph, 1)
        check(connected_input(roto, mover) == [VECTORS], "(e) Shift+wheel up reaches Vectors (got %r)" % connected_input(roto, mover))
        check(same(roto.getInput(BG), bg), "(e) Bg holds the first Constant (got %s)" % name_of(roto.getInput(BG)))
        check(blur.getInput(0) is None, "(e) cycling leaves the Blur without input")
        trigger_edit("undo")
        ok = yield ("until", lambda: same(blur.getInput(0), mover), POLL_TIMEOUT_S)
        check(ok, "one undo restores Constant -> Blur (got %s)" % name_of(blur.getInput(0)))
        check(not connected_input(roto, mover), "one undo disconnects RotoPaint from the arrowhead's Constant (got %r)" % connected_input(roto, mover))
        check(same(roto.getInput(BG), bg), "(e) undo leaves Bg on the first Constant")
        check_no_python_errors("(e)")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
