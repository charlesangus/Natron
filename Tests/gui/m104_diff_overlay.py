"""The node-graph comparison overlay and the merge popover's change rows, in the real application.

A base project holds Blur1 -> Blur2 -> Blur3 and a lone Blur4, with Blur1's size at 3. After it is
saved, Blur1's size goes to 5, Blur2 is deleted without reconnecting, Blur3's size gets keys at
frames 1 and 10, and Blur5 is created. Comparing with the saved base tints Blur5 as added and
Blur1 and Blur3 as changed, leaves Blur4 untinted and draws one ghost, for Blur2. Blur1's popover
is a table: its size row reads "<label> | 5 | 3" (Ours, then Theirs) with Use Ours and Use Theirs,
Blur3's lists its keys and their times and its input, which lost Blur2, and Blur5's that the node
is present here and absent there. Clear Comparison on the merge bar closes the popover and removes
every tint and the ghost; so does clearing it from Python after comparing again.

Then a second base is saved with Blur5 wired to Blur1 just below it. Moving every node by the same
amount marks nothing, and so does moving Blur4 further on its own: no tint, no ghost and no
popover. Deleting Blur5 draws its ghost beside Blur1's moved position.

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

try:
    from PySide6.QtWidgets import QApplication, QMainWindow, QPushButton

    import guitest as gt
    from guitest import check, report, require

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def widget(cls, name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name:
                    return w
            except RuntimeError:
                continue
        return None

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
        ours = widget(QPushButton, "mergePopoverUseOurs_size")
        check(ours is not None and ours.isChecked(), "outside an update preview Use Ours is the active choice")
        check(widget(QPushButton, "mergePopoverOursForAll") is not None and widget(QPushButton, "mergePopoverTheirsForAll") is not None,
              "the popover offers Ours for All and Theirs for All")

        yield from rows_for(app.getNode("Blur5"))
        rows = popover_rows()
        report("NOTE Blur5 rows %r" % rows)
        check(rows == ["Blur5", "Node" + SEP + "present" + SEP + "absent"], "Blur5 lists that it is new (%r)" % rows)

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

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
