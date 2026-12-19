"""A GUI test of shift-dropping a classic pipe on empty space: the tab menu opens listing only node
types that can take the pipe, the node chosen lands at the drop point and is inserted into the pipe,
the inputs the pipe's source can feed carry a halo, and Down/Up move the connection among them. One
undo removes the node and its wiring. Escape instead cancels the creation and leaves the pipe
disconnected, as a plain drop does. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m550-gui/shift_drop GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/classic_graph_shift_drop.py <AppImage or build/fast/App/Natron>'

Cases: (a) Constant -> Blur, Blur's input pipe shift-dropped, Merge chosen: the menu leaves out
generators and node types whose inputs cannot take the Constant's image, inserted on A, highlights,
cycling A -> B -> Mask and wrapping, Enter keeps; (b) undo and redo, no highlight left; (c) Escape;
(d) a plain drop; (e) the same through a click pick-up and a Shift click; (f) a Constant's output
stub shift-dropped, Grade chosen; (g) a lone Blur's unconnected input shift-dropped, Grade chosen:
only the output is offered, the haloed pipe is drawn in another colour, and an undo while the cycle
runs leaves no halo; (h) Shift+wheel steps, and a letter key or a click ends the cycle keeping the
connection; (i) Tab while a Shift-drop cycle runs ends it, and the node Tab creates cycles alone,
leaving no halo or dimmed edge once kept.

Shots: classic_graph_shift_drop_cycle.png (Merge's offered inputs highlighted, mid-cycle) and
classic_graph_shift_drop_end.png.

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
# Between the Constant's bottom and the Blur's top, in scene units, so the pipe has a long run to press.
GAP = 200.0
# Where the pipe is dropped, right of the pipe's middle: clear of every node and pipe.
DROP_OFFSET = (260.0, 0.0)
# How far from the drop point the new node may land, in scene units.
DROP_REACH = 150.0
ORIGIN = (3000.0, 0.0)
SECOND_ORIGIN = (4200.0, 0.0)
THIRD_ORIGIN = (5400.0, 0.0)
FOURTH_ORIGIN = (6600.0, 0.0)
FIFTH_ORIGIN = (7800.0, 0.0)
SIXTH_ORIGIN = (9000.0, 0.0)
MERGE = "Merge"
GRADE = "Grade"
MERGE_B, MERGE_A, MERGE_MASK = 0, 1, 2
SCENE_ONLY = ("USDRead", "GeoCurve")
# A generator, and a node type giving an image whose input takes deep data only.
CANNOT_TAKE_IMAGE = ("Constant", "DeepToImage")
# Above a node's top edge, on the stub of its one input drawn straight up.
INPUT_STUB_PRESS = 15.0
WHEEL_NOTCH = 120

try:
    import faulthandler

    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent, QWheelEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg
    import tabtabtab_natron

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), button, buttons, modifiers))
        QApplication.processEvents()

    def shift_drag(widget, start, end, modifiers=Qt.ShiftModifier):
        """Drags from start to end and releases with modifiers held, the cursor left at end so a menu
        opens there."""
        start, end = QPointF(start), QPointF(end)
        send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            send_mouse(widget, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
        QCursor.setPos(widget.mapToGlobal(end.toPoint()))
        QApplication.processEvents()
        send_mouse(widget, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, modifiers)

    def take_python_errors():
        """What Python wrote to stderr since the last call: the GUI session's stderr catcher, which
        also takes exceptions raised in Qt slots such as the menu's choice."""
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

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def name_of(node):
        return "none" if node is None else node.getScriptName()

    def of_plugin(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def stack(top_id, bottom_id, origin):
        """top_id above bottom_id, joined by a long vertical pipe."""
        top = create(top_id, origin[0], origin[1])
        bottom = create(bottom_id, origin[0], origin[1])
        tx, ty, tw, th = box(top)
        bw = box(bottom)[2]
        bottom.setPosition(tx + tw / 2.0 - bw / 2.0, ty + th + GAP)
        require(bottom.connectInput(0, top), "connect %s to %s" % (top_id, bottom_id))
        return top, bottom

    def pipe_middle(src, dest):
        sx, sy, sw, sh = box(src)
        dx, dy, dw, dh = box(dest)
        return (sx + sw / 2.0, (sy + sh + dy) / 2.0)

    def show(graph, nodes):
        xs = [box(n)[0] for n in nodes] + [box(n)[0] + box(n)[2] for n in nodes]
        ys = [box(n)[1] for n in nodes] + [box(n)[1] + box(n)[3] for n in nodes]
        graph.resetTransform()
        for _ in range(3):
            QApplication.processEvents()
            graph.centerOn((min(xs) + max(xs)) / 2.0 + DROP_OFFSET[0] / 2.0, (min(ys) + max(ys)) / 2.0)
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

    def patch_colour(graph, scene_pt, radius=2):
        """The mean colour of the viewport's pixels around scene_pt, as an (r, g, b) tuple."""
        img = graph.viewport().grab().toImage()
        centre = graph.mapFromScene(QPointF(scene_pt[0], scene_pt[1]))
        total, count = [0, 0, 0], 0
        for dx in range(-radius, radius + 1):
            for dy in range(-radius, radius + 1):
                x, y = centre.x() + dx, centre.y() + dy
                if 0 <= x < img.width() and 0 <= y < img.height():
                    c = img.pixelColor(x, y)
                    total[0] += c.red()
                    total[1] += c.green()
                    total[2] += c.blue()
                    count += 1
        return tuple(v / float(max(1, count)) for v in total)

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

    def choose(popup, line_edit, list_view, text, plugin_id):
        """Filters the open menu by text and picks plugin_id's row with Enter; False when it is not
        listed."""
        line_edit.setText(text)
        QApplication.processEvents()
        model = list_view.model()
        items = getattr(model, "_items", [])
        row = next((r for r, item in enumerate(items) if item["menuobj"].property("natronPluginID") == plugin_id), -1)
        if not check(row >= 0, "the menu filtered by %r offers %s" % (text, plugin_id)):
            return False
        list_view.setCurrentIndex(model.index(row, 0))
        take_python_errors()
        sg.key_click(line_edit, Qt.Key_Return)
        QApplication.processEvents()
        # A posted key press is not spontaneous, so Qt first offers it to the shortcut map, which
        # may take it before the line edit; the menu's choice then never ran.
        if popup.isVisible():
            report("NOTE Enter left the menu open (Python errors: %r); choosing through returnPressed" % take_python_errors())
            line_edit.returnPressed.emit()
            QApplication.processEvents()
        errors = take_python_errors()
        check(not errors, "choosing %s raises no Python error (got %r)" % (plugin_id, errors))
        check(not popup.isVisible(), "choosing %s closes the menu" % plugin_id)
        return True

    def pick(plugin_id, text):
        """Chooses plugin_id in the open menu and returns the node it created, or None."""
        popup, line_edit, list_view = yield from sg.wait_for_popup()
        require(popup is not None, "the tab menu is open")
        before = len(of_plugin(plugin_id))
        if not choose(popup, line_edit, list_view, text, plugin_id):
            sg.close_tab_menu(popup)
            return None
        ok = yield ("until", lambda: len(of_plugin(plugin_id)) > before, POLL_TIMEOUT_S)
        require(ok, "choosing %s creates it" % plugin_id)
        yield ("sleep", SETTLE_MS)
        return of_plugin(plugin_id)[-1]

    def check_near(node, drop, case):
        x, y, w, h = box(node)
        near = (x - DROP_REACH <= drop[0] <= x + w + DROP_REACH) and (y - DROP_REACH <= drop[1] <= y + h + DROP_REACH)
        check(near, "%s: the node lands at the drop point %r (node at %r, size %r)" % (case, drop, (x, y), (w, h)))

    def key(graph, k):
        sg.key_click(graph, k)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def wheel(graph, notches):
        """Turns the wheel over the graph's middle; positive notches scroll up."""
        vp = graph.viewport()
        pos = QPointF(vp.rect().center())
        glob = QPointF(vp.mapToGlobal(pos.toPoint()))
        QApplication.sendEvent(vp, QWheelEvent(pos, glob, QPoint(0, 0), QPoint(0, notches * WHEEL_NOTCH),
                                               Qt.NoButton, Qt.ShiftModifier, Qt.NoScrollPhase, False))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def shift_drop_merge(graph, constant, blur, case):
        """Shift-drops Blur's input pipe right of its middle and chooses Merge; returns the Merge."""
        show(graph, [constant, blur])
        yield ("sleep", SETTLE_MS)
        start = pipe_middle(constant, blur)
        drop = (start[0] + DROP_OFFSET[0], start[1] + DROP_OFFSET[1])
        focused = yield from sg.focus_graph(graph)
        require(focused, "%s: the node graph has the focus" % case)
        shift_drag(graph.viewport(), to_vp(graph, start), to_vp(graph, drop))
        merge = yield from pick(MERGE, "merge")
        require(merge is not None, "%s: the Shift-drop created a Merge" % case)
        check(connected_input(merge, constant) == [MERGE_A],
              "%s: the Constant feeds the Merge's A input (got %r)" % (case, connected_input(merge, constant)))
        check(highlight_of(graph, merge, MERGE_B) == "halo", "%s: the cycle runs, B has a halo" % case)
        return merge

    def steps():
        ok = yield ("until", lambda: sg.root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        gt.section("(a) build")
        constant, blur = stack("Constant", "Blur", ORIGIN)
        graph = sg.root_graph()
        show(graph, [constant, blur])
        yield ("sleep", SETTLE_MS)
        start = pipe_middle(constant, blur)
        drop = (start[0] + DROP_OFFSET[0], start[1] + DROP_OFFSET[1])
        take_python_errors()

        gt.section("(a) the menu leaves out scene- and geometry-only nodes")
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        shift_drag(graph.viewport(), to_vp(graph, start), to_vp(graph, drop))
        popup, line_edit, list_view = yield from sg.wait_for_popup()
        require(popup is not None, "a Shift-drop of Blur's input pipe on empty space opens the tab menu")
        ids = sg.listed_plugin_ids(tabtabtab_natron)
        report("NOTE shift-drop menu lists %d entries" % len(ids))
        check(MERGE in ids and GRADE in ids, "the menu offers %s and %s" % (MERGE, GRADE))
        for pid in SCENE_ONLY:
            check(pid not in ids, "the menu leaves out %s, which gives no image" % pid)
        for pid in CANNOT_TAKE_IMAGE:
            check(pid not in ids, "the menu leaves out %s, which has no input taking the Constant's image" % pid)
        check(same(blur.getInput(0), constant), "while the menu is open, Blur is still fed by the Constant")
        sg.close_tab_menu(popup)
        yield ("sleep", SETTLE_MS)
        check(not of_plugin(MERGE), "closing the menu creates nothing")
        check(same(blur.getInput(0), constant), "closing the menu leaves Constant -> Blur")

        gt.section("(a) create and cycle")
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        shift_drag(graph.viewport(), to_vp(graph, start), to_vp(graph, drop))
        merge = yield from pick(MERGE, "merge")
        require(merge is not None, "the Shift-drop created a Merge")
        check_near(merge, drop, "(a)")
        check(same(blur.getInput(0), merge), "Blur is fed by the Merge (got %s)" % name_of(blur.getInput(0)))
        check(connected_input(merge, constant) == [MERGE_A],
              "the Constant feeds the Merge's A input only (got %r)" % connected_input(merge, constant))
        lit = dict((i, highlight_of(graph, merge, i)) for i in (MERGE_B, MERGE_A, MERGE_MASK))
        check(all(v == "halo" for v in lit.values()), "B, A and Mask, all offered, have a halo (got %r)" % lit)
        stub = highlight_of(graph, merge, -1)
        if stub is not None:
            check(stub == "dimmed", "the Merge's output stub, not offered, is dimmed (got %r)" % stub)
        check(highlight_of(graph, blur, 0) in ("", None), "Blur's input, not the Merge's, has no highlight")

        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge, constant) == [MERGE_B], "Down moves the connection to B (got %r)" % connected_input(merge, constant))
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge, constant) == [MERGE_MASK], "Down again moves it to Mask (got %r)" % connected_input(merge, constant))
        check(highlight_of(graph, merge, MERGE_A) == "halo", "the highlight stays mid-cycle")
        check(same(blur.getInput(0), merge), "cycling leaves Blur fed by the Merge")
        gt.shot("classic_graph_shift_drop_cycle.png")
        yield from key(graph, Qt.Key_Up)
        yield from key(graph, Qt.Key_Up)
        check(connected_input(merge, constant) == [MERGE_A], "Up twice moves it back to A (got %r)" % connected_input(merge, constant))
        yield from key(graph, Qt.Key_Up)
        offered = sorted(i for i, item in edge_items(graph, merge).items() if i >= 0 and item.data(3) == "halo")
        last = offered[-1] if offered else None
        check(connected_input(merge, constant) == [last],
              "Up from A wraps to the last offered input %r (got %r)" % (last, connected_input(merge, constant)))
        yield from key(graph, Qt.Key_Down)
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge, constant) == [MERGE_B], "Down twice wraps back through A to B (got %r)" % connected_input(merge, constant))
        yield from key(graph, Qt.Key_Return)
        lit = dict((i, highlight_of(graph, merge, i)) for i in (MERGE_B, MERGE_A, MERGE_MASK))
        check(all(v == "" for v in lit.values()), "Enter clears the highlights (got %r)" % lit)
        check(connected_input(merge, constant) == [MERGE_B], "Enter keeps the connection on B")
        gt.shot("classic_graph_shift_drop_end.png")
        check_no_python_errors("(a)")
        merge_name = merge.getScriptName()
        merge = None

        gt.section("(b) one undo step")
        trigger_edit("undo")
        ok = yield ("until", lambda: not of_plugin(MERGE), POLL_TIMEOUT_S)
        check(ok, "one undo removes the Merge")
        check(same(blur.getInput(0), constant), "one undo restores Constant -> Blur (got %s)" % name_of(blur.getInput(0)))
        trigger_edit("redo")
        ok = yield ("until", lambda: len(of_plugin(MERGE)) == 1, POLL_TIMEOUT_S)
        check(ok, "redo brings the Merge back")
        if ok:
            redone = of_plugin(MERGE)[0]
            check(redone.getScriptName() == merge_name, "redo brings back the same node (%r)" % redone.getScriptName())
            check(connected_input(redone, constant) == [MERGE_B],
                  "redo restores the final connection to B (got %r)" % connected_input(redone, constant))
            check(same(blur.getInput(0), redone), "redo restores Merge -> Blur")
            redone = None
        trigger_edit("undo")
        ok = yield ("until", lambda: not of_plugin(MERGE), POLL_TIMEOUT_S)
        check(ok, "undo removes the Merge again")
        check(same(blur.getInput(0), constant), "undo restores Constant -> Blur again")
        check(not lit_edges(graph), "after the undo no edge has a halo or is dimmed (got %r)" % lit_edges(graph))
        check_no_python_errors("(b)")

        gt.section("(c) Escape cancels the creation")
        show(graph, [constant, blur])
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        shift_drag(graph.viewport(), to_vp(graph, start), to_vp(graph, drop))
        merge = yield from pick(MERGE, "merge")
        require(merge is not None, "the second Shift-drop created a Merge")
        merge = None
        yield from key(graph, Qt.Key_Escape)
        ok = yield ("until", lambda: not of_plugin(MERGE), POLL_TIMEOUT_S)
        check(ok, "Escape removes the Merge")
        check(blur.getInput(0) is None, "after Escape, Blur's input is disconnected (got %s)" % name_of(blur.getInput(0)))
        redo = edit_menu_action("redo")
        check(redo is None or not redo.isEnabled() or "create" not in redo.text().lower(),
              "Escape leaves no creation to redo (got %r)" % (redo.text() if redo is not None else None))
        redo = None
        check_no_python_errors("(c)")

        gt.section("(d) a plain drop disconnects")
        require(blur.connectInput(0, constant), "reconnect Constant -> Blur")
        show(graph, [constant, blur])
        yield ("sleep", SETTLE_MS)
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        shift_drag(graph.viewport(), to_vp(graph, start), to_vp(graph, drop), Qt.NoModifier)
        yield ("sleep", SETTLE_MS)
        check(sg.visible_popup() is None, "a release without Shift opens no tab menu")
        check(blur.getInput(0) is None, "a release without Shift disconnects Blur's input (got %s)" % name_of(blur.getInput(0)))
        check(not of_plugin(MERGE), "a release without Shift creates nothing")
        check_no_python_errors("(d)")

        gt.section("(e) a click pick-up and a Shift click")
        constant2, blur2 = stack("Constant", "Blur", SECOND_ORIGIN)
        app.clearSelection()
        show(graph, [constant2, blur2])
        yield ("sleep", SETTLE_MS)
        start2 = pipe_middle(constant2, blur2)
        drop2 = (start2[0] + DROP_OFFSET[0], start2[1] + DROP_OFFSET[1])
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        vp = graph.viewport()
        p = to_vp(graph, start2)
        send_mouse(vp, QEvent.MouseMove, p, Qt.NoButton, Qt.NoButton)
        send_mouse(vp, QEvent.MouseButtonPress, p, Qt.LeftButton, Qt.LeftButton)
        send_mouse(vp, QEvent.MouseButtonRelease, p, Qt.LeftButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        q = to_vp(graph, drop2)
        for i in range(1, DRAG_STEPS + 1):
            send_mouse(vp, QEvent.MouseMove, p + (q - p) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.NoButton)
        QCursor.setPos(vp.mapToGlobal(q.toPoint()))
        QApplication.processEvents()
        check(same(blur2.getInput(0), constant2), "holding the picked-up pipe leaves Constant -> Blur")
        send_mouse(vp, QEvent.MouseButtonPress, q, Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        send_mouse(vp, QEvent.MouseButtonRelease, q, Qt.LeftButton, Qt.NoButton, Qt.ShiftModifier)
        merge2 = yield from pick(MERGE, "merge")
        require(merge2 is not None, "a Shift click with the pipe held created a Merge")
        check_near(merge2, drop2, "(e)")
        check(same(blur2.getInput(0), merge2), "the second Blur is fed by the Merge (got %s)" % name_of(blur2.getInput(0)))
        check(connected_input(merge2, constant2) == [MERGE_A],
              "the second Constant feeds the Merge's A input (got %r)" % connected_input(merge2, constant2))
        check(highlight_of(graph, merge2, MERGE_B) == "halo", "the Merge's B input has a halo")
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge2, constant2) == [MERGE_B], "Down moves the connection to B (got %r)" % connected_input(merge2, constant2))
        yield from key(graph, Qt.Key_Return)
        check(highlight_of(graph, merge2, MERGE_B) == "", "Enter clears the highlights")
        merge2 = None
        check_no_python_errors("(e)")

        gt.section("(f) an output stub")
        constant3 = create("Constant", THIRD_ORIGIN[0], THIRD_ORIGIN[1])
        app.clearSelection()
        show(graph, [constant3])
        yield ("sleep", SETTLE_MS)
        x, y, w, h = box(constant3)
        stub_pt = (x + w / 2.0, y + h + 6.0)
        drop3 = (stub_pt[0] + DROP_OFFSET[0], stub_pt[1] + 120.0)
        focused = yield from sg.focus_graph(graph)
        require(focused, "the node graph has the focus")
        shift_drag(graph.viewport(), to_vp(graph, stub_pt), to_vp(graph, drop3))
        grade = yield from pick(GRADE, "grade")
        require(grade is not None, "a Shift-drop of the Constant's output stub created a Grade")
        check_near(grade, drop3, "(f)")
        check(same(grade.getInput(0), constant3), "the Constant feeds the Grade's input (got %s)" % name_of(grade.getInput(0)))
        check(highlight_of(graph, grade, 0) == "halo", "the Grade's Source input has a halo")
        yield from key(graph, Qt.Key_Return)
        check(highlight_of(graph, grade, 0) == "", "Enter clears the highlights")
        check(same(grade.getInput(0), constant3), "Enter keeps the Constant feeding the Grade")
        grade = None
        check_no_python_errors("(f)")

        gt.section("(g) an unconnected input")
        lone = create("Blur", FOURTH_ORIGIN[0], FOURTH_ORIGIN[1] + GAP)
        app.clearSelection()
        show(graph, [lone])
        yield ("sleep", SETTLE_MS)
        x, y, w, h = box(lone)
        stub_in = (x + w / 2.0, y - INPUT_STUB_PRESS)
        drop4 = (stub_in[0] + DROP_OFFSET[0], stub_in[1] - 120.0)
        for attempt in ("kept", "undone"):
            show(graph, [lone])
            yield ("sleep", SETTLE_MS)
            focused = yield from sg.focus_graph(graph)
            require(focused, "the node graph has the focus")
            shift_drag(graph.viewport(), to_vp(graph, stub_in), to_vp(graph, drop4))
            grade4 = yield from pick(GRADE, "grade")
            require(grade4 is not None, "(g) %s: a Shift-drop of the Blur's unconnected input created a Grade" % attempt)
            check(same(lone.getInput(0), grade4), "(g) %s: the Grade feeds the Blur (got %s)" % (attempt, name_of(lone.getInput(0))))
            check(highlight_of(graph, lone, 0) == "halo", "(g) %s: the pipe the Grade's output feeds has a halo" % attempt)
            stub4 = highlight_of(graph, grade4, -1)
            if stub4 is not None:
                check(stub4 == "halo", "(g) %s: the Grade's output stub has a halo (got %r)" % (attempt, stub4))
            check(highlight_of(graph, grade4, 0) == "dimmed", "(g) %s: the Grade's input, not offered, is dimmed" % attempt)
            yield from key(graph, Qt.Key_Down)
            check(same(lone.getInput(0), grade4), "(g) %s: Down leaves the Grade feeding the Blur" % attempt)
            check(grade4.getInput(0) is None, "(g) %s: Down connects nothing to the Grade" % attempt)
            if attempt == "kept":
                gx, gy, gw, gh = box(grade4)
                lx, ly, lw, lh = box(lone)
                nub = (gx + gw / 2.0, gy + gh)
                centre = (lx + lw / 2.0, ly + lh / 2.0)
                on_pipe = (nub[0] + (centre[0] - nub[0]) * 0.4, nub[1] + (centre[1] - nub[1]) * 0.4)
                haloed = patch_colour(graph, on_pipe)
                yield from key(graph, Qt.Key_Return)
                plain = patch_colour(graph, on_pipe)
                check(max(abs(a - b) for a, b in zip(haloed, plain)) > 20.0,
                      "(g) the haloed pipe is drawn in another colour than once kept (%r, then %r)" % (haloed, plain))
                check(highlight_of(graph, lone, 0) == "", "(g) Enter clears the pipe's halo")
                check(same(lone.getInput(0), grade4), "(g) Enter keeps the Grade feeding the Blur")
                grade4 = None
                trigger_edit("undo")
                ok = yield ("until", lambda: lone.getInput(0) is None, POLL_TIMEOUT_S)
                check(ok, "(g) undo removes the Grade")
            else:
                grade4 = None
                trigger_edit("undo")
                ok = yield ("until", lambda: lone.getInput(0) is None, POLL_TIMEOUT_S)
                check(ok, "(g) an undo while the cycle runs removes the Grade")
                yield ("sleep", SETTLE_MS)
                check(highlight_of(graph, lone, 0) in ("", None),
                      "(g) an undo while the cycle runs clears the Blur's pipe halo (got %r)" % highlight_of(graph, lone, 0))
                check(not lit_edges(graph), "(g) no edge has a halo or is dimmed after the undo (got %r)" % lit_edges(graph))
        check_no_python_errors("(g)")

        gt.section("(h) the wheel, a letter key and a click")
        constant5, blur5 = stack("Constant", "Blur", FIFTH_ORIGIN)
        app.clearSelection()
        merge5 = yield from shift_drop_merge(graph, constant5, blur5, "(h) wheel and key")
        yield from wheel(graph, -1)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) the wheel down moves the connection to B (got %r)" % connected_input(merge5, constant5))
        yield from wheel(graph, 1)
        check(connected_input(merge5, constant5) == [MERGE_A], "(h) the wheel up moves it back to A (got %r)" % connected_input(merge5, constant5))
        yield from wheel(graph, -1)
        yield from key(graph, Qt.Key_F)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) a letter key keeps the connection on B (got %r)" % connected_input(merge5, constant5))
        check(all(v == "" for v in (highlight_of(graph, merge5, i) for i in (MERGE_B, MERGE_A, MERGE_MASK))),
              "(h) a letter key clears the highlights")
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) Down after a letter key moves nothing (got %r)" % connected_input(merge5, constant5))
        check(same(blur5.getInput(0), merge5), "(h) the Blur is still fed by the Merge")
        merge5 = None
        trigger_edit("undo")
        ok = yield ("until", lambda: same(blur5.getInput(0), constant5), POLL_TIMEOUT_S)
        check(ok, "(h) undo restores Constant -> Blur")

        merge5 = yield from shift_drop_merge(graph, constant5, blur5, "(h) click")
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) Down moves the connection to B (got %r)" % connected_input(merge5, constant5))
        start5 = pipe_middle(constant5, blur5)
        empty = to_vp(graph, (start5[0] - DROP_OFFSET[0], start5[1] + GAP))
        vp = graph.viewport()
        send_mouse(vp, QEvent.MouseMove, empty, Qt.NoButton, Qt.NoButton)
        send_mouse(vp, QEvent.MouseButtonPress, empty, Qt.LeftButton, Qt.LeftButton)
        send_mouse(vp, QEvent.MouseButtonRelease, empty, Qt.LeftButton, Qt.NoButton)
        vp = None
        yield ("sleep", SETTLE_MS)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) a click keeps the connection on B (got %r)" % connected_input(merge5, constant5))
        check(not lit_edges(graph), "(h) a click clears the highlights (got %r)" % lit_edges(graph))
        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge5, constant5) == [MERGE_B], "(h) Down after a click moves nothing (got %r)" % connected_input(merge5, constant5))
        merge5 = None
        check_no_python_errors("(h)")

        gt.section("(i) Tab while a Shift-drop cycle runs")
        constant6, blur6 = stack("Constant", "Blur", SIXTH_ORIGIN)
        app.clearSelection()
        first = yield from shift_drop_merge(graph, constant6, blur6, "(i) closed menu")
        app.clearSelection()
        app.selectNode(first, False)
        QApplication.processEvents()
        popup, line_edit, list_view = yield from sg.open_tab_menu(graph)
        require(popup is not None, "(i) Tab opens the tab menu while the cycle runs")
        check(not lit_edges(graph), "(i) Tab ends the cycle and clears its highlights (got %r)" % lit_edges(graph))
        sg.close_tab_menu(popup)
        popup = line_edit = list_view = None
        yield ("sleep", SETTLE_MS)
        yield from key(graph, Qt.Key_Down)
        check(connected_input(first, constant6) == [MERGE_A],
              "(i) Down after the closed menu moves nothing (got %r)" % connected_input(first, constant6))
        first = None
        trigger_edit("undo")
        ok = yield ("until", lambda: same(blur6.getInput(0), constant6), POLL_TIMEOUT_S)
        check(ok, "(i) undo restores Constant -> Blur")

        first = yield from shift_drop_merge(graph, constant6, blur6, "(i) create again")
        app.clearSelection()
        app.selectNode(first, False)
        QApplication.processEvents()
        before = len(of_plugin(MERGE))
        popup, line_edit, list_view = yield from sg.open_tab_menu(graph)
        require(popup is not None, "(i) Tab opens the tab menu while the cycle runs")
        chosen = choose(popup, line_edit, list_view, "merge", MERGE)
        popup = line_edit = list_view = None
        require(chosen, "(i) the Tab menu offers Merge")
        ok = yield ("until", lambda: len(of_plugin(MERGE)) > before, POLL_TIMEOUT_S)
        require(ok, "(i) Tab created a second Merge")
        yield ("sleep", SETTLE_MS)
        second = of_plugin(MERGE)[-1]
        check(connected_input(second, first) == [MERGE_A],
              "(i) the first Merge feeds the second's A input (got %r)" % connected_input(second, first))
        check(highlight_of(graph, second, MERGE_B) == "halo", "(i) the second Merge's inputs have a halo")
        lit_first = [e for e in lit_edges(graph) if e[0] == first.getScriptName()]
        check(not lit_first, "(i) the first Merge keeps no highlight (got %r)" % lit_first)
        yield from key(graph, Qt.Key_Return)
        check(not lit_edges(graph), "(i) once kept, no edge has a halo or is dimmed (got %r)" % lit_edges(graph))
        check(connected_input(first, constant6) == [MERGE_A],
              "(i) the first Merge keeps the Constant on A (got %r)" % connected_input(first, constant6))
        check(connected_input(second, first) == [MERGE_A], "(i) Enter keeps the second Merge's connection on A")
        first = second = None
        check_no_python_errors("(i)")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
