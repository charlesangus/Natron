"""A GUI test of plain Tab creation below one selected node: the created node is fed by the
selection on the input auto-connect prefers, the inputs the selection can feed carry a halo, and
Down/Up and Shift+wheel move the connection among them. The selection's former outputs are moved onto
the created node as before, and one undo removes the node and gives them back. Escape instead
discards the creation. Nothing cycles with no node or two nodes selected, or for a node with one
input. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m550-gui/tab_cycle GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/classic_tab_cycle.py <AppImage or build/fast/App/Natron>'

Cases: (a) a Constant feeding the Viewer selected, Merge chosen: fed on A and spliced above the
Viewer, highlights, Down to B, Shift+wheel back to A, Down to B, Enter keeps; (b) one undo restores
Constant -> Viewer, redo replays B; (c) Escape discards the creation; (d) nothing selected and two
nodes selected: no highlights; (e) a Dot, with one input: fed, no highlights.

Shots: classic_tab_cycle_mid.png (Merge's offered inputs highlighted, mid-cycle).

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
GAP = 200.0
ORIGIN = (3000.0, 0.0)
SECOND_ORIGIN = (4200.0, 0.0)
MERGE = "Merge"
DOT = "Dot"
MERGE_B, MERGE_A, MERGE_MASK = 0, 1, 2
WHEEL_NOTCH = 120

try:
    import faulthandler

    from PySide6.QtCore import QPoint, QPointF, Qt
    from PySide6.QtGui import QWheelEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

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

    def show(graph, nodes):
        xs = [box(n)[0] for n in nodes] + [box(n)[0] + box(n)[2] for n in nodes]
        ys = [box(n)[1] for n in nodes] + [box(n)[1] + box(n)[3] for n in nodes]
        graph.resetTransform()
        for _ in range(3):
            QApplication.processEvents()
            graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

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

    def highlights(graph, node):
        return dict((i, item.data(3) or "") for i, item in edge_items(graph, node).items())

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

    def tab_create(graph, selected, plugin_id, text):
        """Selects exactly the nodes of selected, presses Tab over the graph and chooses plugin_id;
        returns the node it created, or None."""
        app.clearSelection()
        for node in selected:
            app.selectNode(node, False)
        QApplication.processEvents()
        popup, line_edit, list_view = yield from sg.open_tab_menu(graph)
        require(popup is not None, "Tab opens the tab menu")
        before = len(of_plugin(plugin_id))
        if not choose(popup, line_edit, list_view, text, plugin_id):
            sg.close_tab_menu(popup)
            return None
        ok = yield ("until", lambda: len(of_plugin(plugin_id)) > before, POLL_TIMEOUT_S)
        require(ok, "choosing %s creates it" % plugin_id)
        yield ("sleep", SETTLE_MS)
        return of_plugin(plugin_id)[-1]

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

    def undo_creation(plugin_id, case):
        before = len(of_plugin(plugin_id))
        trigger_edit("undo")
        ok = yield ("until", lambda: len(of_plugin(plugin_id)) < before, POLL_TIMEOUT_S)
        check(ok, "%s: undo removes the %s" % (case, plugin_id))

    def steps():
        ok = yield ("until", lambda: sg.root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        gt.section("(a) build")
        constant = create("Constant", ORIGIN[0], ORIGIN[1])
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        cx, cy, cw, ch = box(constant)
        viewer.setPosition(cx, cy + ch + GAP)
        require(viewer.connectInput(0, constant), "connect Constant -> Viewer")
        graph = sg.root_graph()
        show(graph, [constant, viewer])
        yield ("sleep", SETTLE_MS)
        take_python_errors()

        gt.section("(a) create and cycle")
        merge = yield from tab_create(graph, [constant], MERGE, "merge")
        require(merge is not None, "Tab with the Constant selected created a Merge")
        check(connected_input(merge, constant) == [MERGE_A],
              "the Constant feeds the Merge's preferred A input only (got %r)" % connected_input(merge, constant))
        check(same(viewer.getInput(0), merge), "the Viewer is moved onto the Merge (got %s)" % name_of(viewer.getInput(0)))
        lit = dict((i, highlight_of(graph, merge, i)) for i in (MERGE_B, MERGE_A, MERGE_MASK))
        check(all(v == "halo" for v in lit.values()), "B, A and Mask, all offered, have a halo (got %r)" % lit)
        check(highlight_of(graph, viewer, 0) in ("", None), "the Viewer's input, not the Merge's, has no highlight")

        yield from key(graph, Qt.Key_Down)
        check(connected_input(merge, constant) == [MERGE_B], "Down moves the connection to B (got %r)" % connected_input(merge, constant))
        check(same(viewer.getInput(0), merge), "cycling leaves the Viewer fed by the Merge")
        check(highlight_of(graph, merge, MERGE_A) == "halo", "the highlight stays mid-cycle")
        gt.shot("classic_tab_cycle_mid.png")
        yield from wheel(graph, 1)
        check(connected_input(merge, constant) == [MERGE_A], "the wheel up moves it back to A (got %r)" % connected_input(merge, constant))
        yield from wheel(graph, -1)
        check(connected_input(merge, constant) == [MERGE_B], "the wheel down moves it to B again (got %r)" % connected_input(merge, constant))
        scale_before = graph.transform().m11()
        yield from wheel(graph, 1, Qt.NoModifier)
        check(graph.transform().m11() != scale_before, "a plain wheel zooms the graph")
        check(connected_input(merge, constant) == [MERGE_B], "a plain wheel leaves the connection on B (got %r)" % connected_input(merge, constant))
        lit = highlights(graph, merge)
        check(lit.get(MERGE_B) == "halo" and lit.get(MERGE_A) == "halo", "a plain wheel leaves the highlights (got %r)" % lit)
        yield from key(graph, Qt.Key_Return)
        lit = highlights(graph, merge)
        check(all(v == "" for v in lit.values()), "Enter clears the highlights (got %r)" % lit)
        check(connected_input(merge, constant) == [MERGE_B], "Enter keeps the connection on B")
        check_no_python_errors("(a)")
        merge_name = merge.getScriptName()
        merge = None

        gt.section("(b) one undo step")
        yield from undo_creation(MERGE, "(b)")
        check(not of_plugin(MERGE), "(b) no Merge is left")
        check(same(viewer.getInput(0), constant), "one undo restores Constant -> Viewer (got %s)" % name_of(viewer.getInput(0)))
        trigger_edit("redo")
        ok = yield ("until", lambda: len(of_plugin(MERGE)) == 1, POLL_TIMEOUT_S)
        check(ok, "redo brings the Merge back")
        if ok:
            redone = of_plugin(MERGE)[0]
            check(redone.getScriptName() == merge_name, "redo brings back the same node (%r)" % redone.getScriptName())
            check(connected_input(redone, constant) == [MERGE_B],
                  "redo replays the final connection to B (got %r)" % connected_input(redone, constant))
            check(same(viewer.getInput(0), redone), "redo restores Merge -> Viewer")
            redone = None
        yield from undo_creation(MERGE, "(b) again")
        check(same(viewer.getInput(0), constant), "undo restores Constant -> Viewer again")
        check_no_python_errors("(b)")

        gt.section("(c) Escape discards the creation")
        show(graph, [constant, viewer])
        merge = yield from tab_create(graph, [constant], MERGE, "merge")
        require(merge is not None, "the second Tab created a Merge")
        check(highlight_of(graph, merge, MERGE_A) == "halo", "the second Merge's A input has a halo")
        merge = None
        yield from key(graph, Qt.Key_Escape)
        ok = yield ("until", lambda: not of_plugin(MERGE), POLL_TIMEOUT_S)
        check(ok, "Escape removes the Merge")
        check(same(viewer.getInput(0), constant), "after Escape, the Constant feeds the Viewer again (got %s)" % name_of(viewer.getInput(0)))
        redo = edit_menu_action("redo")
        check(redo is None or not redo.isEnabled() or "create" not in redo.text().lower(),
              "Escape leaves no creation to redo (got %r)" % (redo.text() if redo is not None else None))
        redo = None
        check_no_python_errors("(c)")

        gt.section("(d) no cycle with no node or two nodes selected")
        other = create("Constant", SECOND_ORIGIN[0], SECOND_ORIGIN[1])
        show(graph, [constant, viewer, other])
        for case, selected in (("nothing selected", []), ("two selected", [constant, other])):
            merge = yield from tab_create(graph, selected, MERGE, "merge")
            require(merge is not None, "Tab with %s created a Merge" % case)
            lit = highlights(graph, merge)
            check(all(v == "" for v in lit.values()), "%s: the Merge's inputs have no highlight (got %r)" % (case, lit))
            check(not connected_input(merge, constant) and not connected_input(merge, other),
                  "%s: the Merge is fed by no Constant" % case)
            yield from key(graph, Qt.Key_Down)
            check(not connected_input(merge, constant) and not connected_input(merge, other),
                  "%s: Down connects nothing" % case)
            merge = None
            yield from undo_creation(MERGE, "(d) " + case)
        check(same(viewer.getInput(0), constant), "(d) leaves Constant -> Viewer")
        check_no_python_errors("(d)")

        gt.section("(e) a node with one input")
        show(graph, [constant, viewer])
        dot = yield from tab_create(graph, [constant], DOT, "dot")
        require(dot is not None, "Tab with the Constant selected created a Dot")
        check(connected_input(dot, constant) == [0], "the Constant feeds the Dot (got %r)" % connected_input(dot, constant))
        lit = highlights(graph, dot)
        check(all(v == "" for v in lit.values()), "the Dot's input has no highlight (got %r)" % lit)
        yield from key(graph, Qt.Key_Down)
        check(connected_input(dot, constant) == [0], "Down leaves the Dot's input as it was")
        dot = None
        yield from undo_creation(DOT, "(e)")
        check(same(viewer.getInput(0), constant), "(e) undo restores Constant -> Viewer")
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
