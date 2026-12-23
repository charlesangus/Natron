"""The node-graph comparison overlay and the merge popover's change rows, in the real application.

A base project holds Blur1 -> Blur2 -> Blur3 and a lone Blur4, with Blur1's size at 3. After it is
saved, Blur1's size goes to 5, Blur2 is deleted without reconnecting, Blur3's size gets keys at
frames 1 and 10, and Blur5 is created. Comparing with the saved base tints Blur5 as added and
Blur1 and Blur3 as changed, leaves Blur4 untinted and draws one ghost, for Blur2. Blur1's popover
is a table: its size row reads "<label> | 5 | 3" (Ours, then Theirs) with plain Use Ours and Use
Theirs buttons, the Ours value highlighted as the default and, with one row, no Ours for All or
Theirs for All. Blur3's lists its keys and their times and its input, which lost Blur2, and Blur5's
that the node is present here and absent there, with Use Ours and Use Theirs. The changed and
added nodes carry the change badge and Blur4 does not; clicking Blur5's badge opens its popover,
and clicking the badge on Blur2's ghost opens the ghost's, whose node row offers Use Theirs to
bring it back. Clear Comparison on the merge bar closes the popover and removes
every tint and the ghost; so does clearing it from Python after comparing again.

Then a second base is saved with Blur5 wired to Blur1 just below it. Moving every node by the same
amount marks nothing, and so does moving Blur4 further on its own: no tint, no ghost and no
popover. Deleting Blur5 draws its ghost beside Blur1's moved position.

Last, N in the node graph opens the rename editor on the selected Blur1, starting from its script
name; Return renames it, and Edit > Undo gives the old name back. N, typed on whichever widget has
the keyboard focus, also opens the editor while a comparison is shown, while Blur1's merge popover
is open, and after Escape has dismissed that popover, which hands the focus back to the graph.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m104_diff_overlay.py
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
BLUR = "Blur"
SIZE = "size"
SEP = " | "
# Where NodeGui puts the change badge's centre: left of the node's top-right corner by half the
# warning ellipse, half the link badge and a 2 px gap.
BADGE_OFFSET = 10.0 / 2.0 + 18.0 / 2.0 + 2.0
RENAMED = "Renamed1"

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QFrame, QLabel, QLineEdit, QMainWindow, QPushButton

    import guitest as gt
    from guitest import check, report, require

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    _held = []

    def hold(w):
        """Keeps w's wrapper alive for the rest of the run, so the wrappers of its children stay valid."""
        if w is not None:
            _held.append(w)
        return w

    def widget(cls, name, shown=False):
        """The widget of class cls called name, the visible one when shown: the popover deletes
        its rows' widgets only once events run."""
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and (w.isVisible() or not shown):
                    return w
            except RuntimeError:
                continue
        return None

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def undo(label):
        a = edit_menu_action("undo")
        if not check(a is not None and a.isEnabled(), "Edit > Undo is enabled to undo " + label):
            return False
        a.trigger()
        QApplication.processEvents()
        return True

    def top_level_graph():
        labels = set(n.getScriptName() for n in app.getChildren())
        graphs = [g for g in gt.widgets_of("NodeGraph") if g.objectName() not in labels]
        return hold(graphs[0]) if graphs else None

    def look_at(graph, scene):
        graph.resetTransform()
        graph.centerOn(QPointF(scene[0], scene[1]))
        QApplication.processEvents()

    def click_at(graph, scene):
        port = graph.viewport()
        pos = QPointF(graph.mapFromScene(QPointF(scene[0], scene[1])))
        glob = QPointF(port.mapToGlobal(pos))
        QApplication.sendEvent(port, QMouseEvent(QEvent.MouseButtonPress, pos, glob, Qt.LeftButton, Qt.LeftButton, Qt.NoModifier))
        QApplication.processEvents()
        QApplication.sendEvent(port, QMouseEvent(QEvent.MouseButtonRelease, pos, glob, Qt.LeftButton, Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def press(target, key):
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier))
        QApplication.processEvents()

    def default_cell(name):
        """Which of the row's value cells the popover highlights as kept by default: "ours",
        "theirs", or a description of what it found."""
        ours = widget(QLabel, "mergePopoverOurs_" + name, True)
        theirs = widget(QLabel, "mergePopoverTheirs_" + name, True)
        if ours is None or theirs is None:
            return "missing"
        marked = [side for side, cell in (("ours", ours), ("theirs", theirs)) if cell.property("mergeDefault")]
        return marked[0] if len(marked) == 1 else repr(marked)

    def rename_dialog():
        found = [w for w in gt.widgets_of("EditNodeNameDialog") if w.isVisible()]
        return hold(found[0]) if found else None

    def activate_main_window():
        """Makes the main window active again once the rename editor, a window of its own, is gone."""
        win = main_window()
        win.activateWindow()
        yield ("until", lambda: win.isActiveWindow() and rename_dialog() is None, 10.0)

    def rename_on_focus(label, node, name):
        """Types N on the widget that has the keyboard focus, as the keyboard does, and checks that
        the rename editor opens on node; Escape then closes it without renaming."""
        yield from activate_main_window()
        focus = QApplication.focusWidget()
        report("NOTE %s: the focus is on %s %r" % (label, gt.class_name(focus) if focus is not None else None,
                                                    focus.objectName() if focus is not None else None))
        if not check(focus is not None, label + ": a widget has the keyboard focus"):
            return
        press(focus, Qt.Key_N)
        focus = None
        ok = yield ("until", lambda: rename_dialog() is not None, POLL_TIMEOUT_S)
        if not check(ok, label + ": N opens the rename editor"):
            return
        fields = rename_dialog().findChildren(QLineEdit)
        check(len(fields) == 1 and fields[0].text() == name, label + ": the rename editor starts from %s (%r)"
              % (name, [f.text() for f in fields]))
        fields = None
        press(rename_dialog(), Qt.Key_Escape)
        ok = yield ("until", lambda: rename_dialog() is None, POLL_TIMEOUT_S)
        check(ok, label + ": Escape closes the rename editor")
        check(node.getScriptName() == name, label + ": Escape leaves the name as it was (%r)" % node.getScriptName())

    def bar_compares():
        return str(app.mergeBarMode()) == "comparison"

    def popover_rows():
        return [str(r) for r in app.getMergePopoverRows()]

    def cells(row):
        return row.split(SEP)

    def blur(name, x, y, source=None):
        node = app.createNode(BLUR)
        require(node is not None, "create " + name, gt.plugin_problem(BLUR))
        node.setScriptName(name)
        node.setPosition(x, y)
        if source is not None:
            require(node.connectInput(0, source), "connect %s to %s" % (source.getScriptName(), name))
        return node

    def tints(names):
        return dict((name, app.getDiffTint(app.getNode(name))) for name in names)

    def rows_for(node):
        """Opens node's merge popover and waits until it lists the node."""
        require(app.openMergePopover(node), "open the merge popover of " + node.getScriptName())
        name = node.getScriptName()
        yield ("until", lambda: popover_rows()[:1] == [name], POLL_TIMEOUT_S)

    def check_cleared(label, names):
        found = tints(names)
        check(all(t == "" for t in found.values()), "%s: no node is tinted (%r)" % (label, found))
        check(app.getDiffGhostCount() == 0, "%s: no ghost is drawn (got %d)" % (label, app.getDiffGhostCount()))

    def steps():
        gt.section("base")
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()

        base = os.path.join(gt.OUT, "m104_diff_base.ntpz")
        blur1 = blur("Blur1", 0, 0)
        blur2 = blur("Blur2", 0, 150, blur1)
        blur3 = blur("Blur3", 0, 300, blur2)
        blur("Blur4", 300, 0)
        blur1.getParam(SIZE).set(3.0, 3.0)
        input_label = str(blur3.getInputLabel(0))
        require(app.saveProjectAs(base), "save the base")

        gt.section("edits")
        blur1.getParam(SIZE).set(5.0, 5.0)
        blur2.destroy(False)
        yield ("sleep", SETTLE_MS)
        size3 = blur3.getParam(SIZE)
        for dim in range(2):
            size3.setValueAtTime(1.0, 1, dim)
            size3.setValueAtTime(6.0, 10, dim)
        blur("Blur5", 300, 300)
        yield ("sleep", SETTLE_MS)

        gt.section("compare")
        names = ["Blur1", "Blur3", "Blur4", "Blur5"]
        require(app.compareWithFile(base), "compare with the base")
        ok = yield ("until", lambda: app.getDiffGhostCount() > 0, POLL_TIMEOUT_S)
        check(ok, "the comparison draws its ghosts")
        found = tints(names)
        report("NOTE tints %r" % found)
        added = [n for n, t in found.items() if t == "added"]
        changed = [n for n, t in found.items() if t == "changed"]
        check(added == ["Blur5"], "one node is tinted as added, Blur5 (%r)" % added)
        check(sorted(changed) == ["Blur1", "Blur3"], "two nodes are tinted as changed, Blur1 and Blur3 (%r)" % changed)
        check(found["Blur4"] == "", "the untouched Blur4 is not tinted (%r)" % found["Blur4"])
        check(app.getDiffGhostCount() == 1, "one ghost is drawn, for Blur2 (got %d)" % app.getDiffGhostCount())
        ok = yield ("until", bar_compares, POLL_TIMEOUT_S)
        check(ok, "the merge bar shows the comparison")
        gt.shot("m104_diff_overlay.png")

        gt.section("popover")
        yield from rows_for(app.getNode("Blur1"))
        rows = popover_rows()
        report("NOTE Blur1 rows %r" % rows)
        check(len(rows) == 2 and rows[0] == "Blur1" and cells(rows[1])[1:] == ["5", "3"],
              "Blur1 lists one row, its size: 5 here, 3 in the base (%r)" % rows)
        check(widget(QPushButton, "mergePopoverUseOurs_size") is not None and widget(QPushButton, "mergePopoverUseTheirs_size") is not None,
              "Blur1's size row offers Use Ours and Use Theirs")
        ours = widget(QPushButton, "mergePopoverUseOurs_size", True)
        theirs = widget(QPushButton, "mergePopoverUseTheirs_size", True)
        check(ours is not None and theirs is not None and not ours.isCheckable() and not theirs.isCheckable()
              and not ours.isDefault() and not ours.autoDefault() and not theirs.isDefault() and not theirs.autoDefault(),
              "Use Ours and Use Theirs are plain buttons")
        check(default_cell(SIZE) == "ours", "outside an update preview the Ours value is highlighted as the default (%s)" % default_cell(SIZE))
        check(widget(QPushButton, "mergePopoverOursForAll", True) is None and widget(QPushButton, "mergePopoverTheirsForAll", True) is None,
              "with one row the popover offers no Ours for All or Theirs for All")

        yield from rows_for(app.getNode("Blur5"))
        rows = popover_rows()
        report("NOTE Blur5 rows %r" % rows)
        check(rows == ["Blur5", "Node" + SEP + "present" + SEP + "absent"], "Blur5 lists that it is new (%r)" % rows)
        check(widget(QPushButton, "mergePopoverUseOurs_node", True) is not None and widget(QPushButton, "mergePopoverUseTheirs_node", True) is not None,
              "Blur5's node row offers Use Ours and Use Theirs")
        check(default_cell("node") == "ours", "Blur5 stays by default (%s)" % default_cell("node"))
        check(widget(QPushButton, "mergePopoverOursForAll", True) is None, "Blur5's one row offers no Ours for All")

        gt.section("badges")
        graph = top_level_graph()
        require(graph is not None, "the node graph is up")
        for name, shown in (("Blur1", True), ("Blur3", True), ("Blur5", True), ("Blur4", False)):
            check(app.isChangeMarkerShown(app.getNode(name)) == shown,
                  "%s %s the change badge" % (name, "carries" if shown else "does not carry"))
        blur5 = app.getNode("Blur5")
        x, y = blur5.getPosition()
        w, _ = blur5.getSize()
        look_at(graph, (x + w / 2.0, y))
        click_at(graph, (x + w - BADGE_OFFSET, y))
        ok = yield ("until", lambda: popover_rows()[:1] == ["Blur5"], POLL_TIMEOUT_S)
        check(ok, "clicking the added Blur5's badge opens its popover (%r)" % popover_rows())
        ghost = app.getDiffGhostRect(0)
        badge = app.getDiffGhostBadgeRect(0)
        report("NOTE ghost %r, badge %r" % ((ghost.x1, ghost.y1, ghost.x2, ghost.y2), (badge.x1, badge.y1, badge.x2, badge.y2)))
        require(badge.x2 > badge.x1 and badge.y2 > badge.y1, "the ghost draws a change badge")
        centre = ((badge.x1 + badge.x2) / 2.0, (badge.y1 + badge.y2) / 2.0)
        check(ghost.x1 < centre[0] < ghost.x2 and abs(centre[1] - min(ghost.y1, ghost.y2)) < 1.0,
              "the ghost's badge sits on its top edge, as a node's does")
        look_at(graph, centre)
        click_at(graph, centre)
        ok = yield ("until", lambda: popover_rows()[:1] == ["Blur2"], POLL_TIMEOUT_S)
        check(ok, "clicking the ghost's badge opens Blur2's popover (%r)" % popover_rows())
        rows = popover_rows()
        check(rows == ["Blur2", "Node" + SEP + "absent" + SEP + "present"], "Blur2's ghost lists that it is gone (%r)" % rows)
        check(widget(QPushButton, "mergePopoverUseTheirs_node", True) is not None, "Blur2's ghost offers Use Theirs to bring it back")
        check(default_cell("node") == "ours", "Blur2 stays gone by default (%s)" % default_cell("node"))

        yield from rows_for(app.getNode("Blur3"))
        rows = popover_rows()
        report("NOTE Blur3 rows %r" % rows)
        check(rows[:1] == ["Blur3"], "Blur3's heading comes first (%r)" % rows)
        keys = [r for r in rows[1:] if "2 keys" in cells(r)[1] and "added at 1, 10" in cells(r)[1]]
        check(len(keys) == 1, "Blur3 lists its two new keys and their times under Ours (%r)" % rows)
        lost = [r for r in rows[1:] if r.startswith("Input") and cells(r)[1:] == ["none", "Blur2"]]
        check(len(lost) == 1, "Blur3 lists its input, unconnected here and Blur2 in the base (%r)" % rows)
        report("NOTE Blur3 input %r is labelled %r" % (lost, input_label))
        check(widget(QPushButton, "mergePopoverUseTheirs_size") is not None, "Blur3's size row offers Use Theirs")
        gt.shot("m104_diff_popover.png")

        gt.section("clear")
        clear = widget(QPushButton, "mergeBarClearComparison")
        require(clear is not None and clear.isEnabled(), "the Clear Comparison button is enabled")
        clear.click()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check_cleared("after Clear Comparison", names)
        check(len(app.getMergePopoverRows()) == 0, "the popover is closed after Clear Comparison")

        require(app.compareWithFile(base), "compare with the base again")
        ok = yield ("until", lambda: app.getDiffGhostCount() == 1, POLL_TIMEOUT_S)
        check(ok, "comparing again draws the ghost again")
        app.clearGraphComparison()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check_cleared("after clearing from Python", names)

        gt.section("layout")
        layout_base = os.path.join(gt.OUT, "m104_diff_layout_base.ntpz")
        layout_names = ["Blur1", "Blur3", "Blur4", "Blur5"]
        blur5 = app.getNode("Blur5")
        blur5.setPosition(0, 60)
        require(blur5.connectInput(0, app.getNode("Blur1")), "connect Blur1 to Blur5")
        yield ("sleep", SETTLE_MS)
        require(app.saveProjectAs(layout_base), "save the layout base")
        for name in layout_names:
            node = app.getNode(name)
            x, y = node.getPosition()
            node.setPosition(x + 500, y + 300)
        yield ("sleep", SETTLE_MS)

        require(app.compareWithFile(layout_base), "compare the moved graph with the layout base")
        ok = yield ("until", bar_compares, POLL_TIMEOUT_S)
        check(ok, "the merge bar shows the layout comparison")
        yield ("sleep", SETTLE_MS)
        found = tints(layout_names)
        report("NOTE tints after moving everything %r" % found)
        check(all(t == "" for t in found.values()), "moving every node alike marks none (%r)" % found)
        check(app.getDiffGhostCount() == 0, "moving every node alike draws no ghost (got %d)" % app.getDiffGhostCount())

        blur4 = app.getNode("Blur4")
        x, y = blur4.getPosition()
        blur4.setPosition(x + 200, y)
        yield ("sleep", SETTLE_MS)
        require(app.compareWithFile(layout_base), "compare after moving Blur4 on its own")
        ok = yield ("until", bar_compares, POLL_TIMEOUT_S)
        check(ok, "the merge bar shows the comparison after moving Blur4")
        yield ("sleep", SETTLE_MS)
        found = tints(layout_names)
        report("NOTE tints after moving Blur4 %r" % found)
        check(all(t == "" for t in found.values()), "moving Blur4 on its own marks no node (%r)" % found)
        check(app.getDiffGhostCount() == 0, "moving Blur4 on its own draws no ghost (got %d)" % app.getDiffGhostCount())
        check(not app.openMergePopover(blur4), "Blur4 has no popover, as nothing about it differs")
        gt.shot("m104_diff_moved.png")

        blur1 = app.getNode("Blur1")
        app.getNode("Blur5").destroy(False)
        yield ("sleep", SETTLE_MS)
        require(app.compareWithFile(layout_base), "compare after deleting Blur5")
        ok = yield ("until", lambda: app.getDiffGhostCount() == 1, POLL_TIMEOUT_S)
        check(ok, "deleting Blur5 draws one ghost (got %d)" % app.getDiffGhostCount())
        ghost = app.getDiffGhostRect(0)
        bx, by = blur1.getPosition()
        width, _ = blur1.getSize()
        report("NOTE Blur5's ghost at (%g, %g), Blur1 at (%g, %g), node width %g" % (ghost.x1, ghost.y1, bx, by, width))
        check(abs(ghost.x1 - bx) <= width and abs(ghost.y1 - by) <= width,
              "Blur5's ghost sits within a node width of Blur1's moved position")
        gt.shot("m104_diff_ghost_placed.png")
        app.clearGraphComparison()
        QApplication.processEvents()

        gt.section("rename")
        graph = top_level_graph()
        require(graph is not None, "the node graph is up")
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        report("NOTE the main window is active: %r" % ok)
        app.selectNode(blur1, True)
        QApplication.processEvents()
        graph.setFocus()
        press(graph, Qt.Key_N)
        ok = yield ("until", lambda: rename_dialog() is not None, POLL_TIMEOUT_S)
        require(ok, "N in the node graph opens the rename editor")
        dialog = rename_dialog()
        fields = dialog.findChildren(QLineEdit)
        require(len(fields) == 1, "the rename editor has one text field")
        check(fields[0].text() == "Blur1", "the rename editor starts from the script name (%r)" % fields[0].text())
        fields[0].setText(RENAMED)
        press(dialog, Qt.Key_Return)
        ok = yield ("until", lambda: blur1.getScriptName() == RENAMED, POLL_TIMEOUT_S)
        check(ok, "Return renames Blur1 to %s (%r)" % (RENAMED, blur1.getScriptName()))
        check(app.getNode(RENAMED) is not None and app.getNode("Blur1") is None, "the project finds the node by its new name")
        if undo("the rename"):
            ok = yield ("until", lambda: blur1.getScriptName() == "Blur1", POLL_TIMEOUT_S)
            check(ok, "undoing the rename gives back Blur1 (%r)" % blur1.getScriptName())

        require(app.compareWithFile(base), "compare with the base to rename during a comparison")
        ok = yield ("until", bar_compares, POLL_TIMEOUT_S)
        require(ok, "the merge bar shows the comparison")
        app.selectNode(blur1, True)
        QApplication.processEvents()
        graph.setFocus()
        yield from rename_on_focus("during the comparison", blur1, "Blur1")
        yield from rows_for(blur1)
        require(popover_rows()[:1] == ["Blur1"], "Blur1's popover is open (%r)" % popover_rows())
        yield from rename_on_focus("with Blur1's popover open", blur1, "Blur1")
        yield from activate_main_window()
        popover = widget(QFrame, "MergePopover", True)
        require(popover is not None, "Blur1's popover is still shown")
        press(popover, Qt.Key_Escape)
        popover = None
        ok = yield ("until", lambda: len(app.getMergePopoverRows()) == 0, POLL_TIMEOUT_S)
        require(ok, "Escape dismisses the popover")
        focus = QApplication.focusWidget()
        check(focus is not None and gt.class_name(focus) == "NodeGraph",
              "dismissing the popover gives the focus back to the node graph (%r)" % (gt.class_name(focus) if focus is not None else None))
        focus = None
        yield from rename_on_focus("after dismissing the popover", blur1, "Blur1")
        app.clearGraphComparison()
        QApplication.processEvents()

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
