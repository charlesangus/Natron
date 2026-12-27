"""The merge popover's conflict buttons, the merge bar and the conflict badge, in the real application.

A template (Blur1 -> Blur2) is saved as version 1 and as version 2, where Blur1's size is 4. It is
imported, the artist sets Blur1's size to 2, and the update to version 2 raises one conflict on that
folded knob, for all its dimensions. No dialog opens: the node graph's merge bar counts the conflict
and the graph frames Blur1, which carries the badge. Next Conflict on the merge bar opens Blur1's
popover, which lists the conflict. The conflict is resolved from the popover with Theirs, Base and
Mine in turn, each undone with Edit > Undo, which brings the conflict back. With one conflict the
popover offers no Ours for All or Theirs for All; Theirs clears the conflict and the badge, undoing
it brings them back, and the project saved like that and reopened puts the merge bar in conflict
mode with the same count; Theirs in the reopened Blur1's popover clears the badge it came up with.

Then an input conflict: version 2 of a second template feeds Blur2 from a new Blur3, the artist
feeds it from Artist, and the update keeps Artist with a conflict in Blur2's popover. Theirs there
reconnects Blur2 to Blur3, and Edit > Undo puts Artist back and the conflict with it.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m104_merge_conflicts.py
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
BLUR = "Blur"
SIZE = "size"
ARTIST_SIZE = 2.0
SUPERVISOR_SIZE = 4.0

try:
    from PySide6.QtCore import QPointF
    from PySide6.QtWidgets import QApplication, QLabel, QMainWindow, QPushButton

    import NatronEngine

    import guitest as gt
    from guitest import check, report, require

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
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

    def undo_text():
        a = edit_menu_action("undo")
        if a is None:
            return None
        return (a.isEnabled(), a.text())

    def widget(cls, name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name:
                    return w
            except RuntimeError:
                continue
        return None

    def shown_widget(cls, name):
        """The visible widget of class cls called name: every node graph has its own merge bar."""
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def bar_count():
        label = shown_widget(QLabel, "mergeBarConflictCount")
        return label.text() if label is not None else None

    def bar_counts(count):
        want = "1 merge conflict" if count == 1 else "%d merge conflicts" % count
        return app.mergeBarMode() == "conflicts" and bar_count() == want

    def framed(node):
        """Whether node's centre lies in the middle half of the root node graph's view."""
        view = root_graph()
        if view is None or node is None:
            return False
        x, y = node.getPosition()
        w, h = node.getSize()
        at = view.mapFromScene(QPointF(x + w / 2.0, y + h / 2.0))
        port = view.viewport().rect()
        return (abs(at.x() - port.center().x()) <= port.width() / 4.0
                and abs(at.y() - port.center().y()) <= port.height() / 4.0)

    def pan_away(node):
        view = root_graph()
        if view is None or node is None:
            return
        x, y = node.getPosition()
        view.centerOn(QPointF(x + 5000.0, y + 5000.0))
        QApplication.processEvents()

    def button(name):
        return widget(QPushButton, name)

    def conflict_nodes():
        return [str(c["node"]) for c in app.getMergeConflicts()]

    def popover_rows():
        return [str(r) for r in app.getMergePopoverRows()]

    def open_popover(node, label):
        """Opens node's merge popover and returns its conflict row, or None when it lists none."""
        require(app.openMergePopover(node), "%s: open %s's popover" % (label, node.getScriptName()))
        ok = yield ("until", lambda: popover_rows()[:1] == [node.getScriptName()], POLL_TIMEOUT_S)
        require(ok, "%s: the popover is on %s (%r)" % (label, node.getScriptName(), popover_rows()))
        rows = popover_rows()
        return rows[1] if len(rows) > 1 else None

    def open_next_conflict(label):
        """Opens the popover of the next conflicted node with the merge bar's Next Conflict button."""
        b = shown_widget(QPushButton, "mergeBarNextConflict")
        require(b is not None and b.isEnabled(), "%s: the merge bar shows Next Conflict" % label)
        b.click()
        QApplication.processEvents()
        ok = yield ("until", lambda: app.isMergePopoverOpen() and len(popover_rows()) > 1, POLL_TIMEOUT_S)
        require(ok, "%s: Next Conflict opens a conflicted node's popover" % label)

    def choice_button(text):
        """The popover's button for the first conflict's choice reading text."""
        for w in QApplication.allWidgets():
            try:
                if (isinstance(w, QPushButton) and w.objectName().startswith("mergePopoverChoice_0_")
                        and w.text() == text and w.isVisible()):
                    return w
            except RuntimeError:
                continue
        return None

    def size_of(node):
        param = node.getParam(SIZE)
        return (param.getValue(0), param.getValue(1))

    def click(name):
        b = shown_widget(QPushButton, name)
        if not check(b is not None and b.isEnabled(), "the %s button is enabled" % name):
            return False
        b.click()
        QApplication.processEvents()
        return True

    def source_of(node):
        source = node.getInput(0)
        return source.getScriptName() if source is not None else None

    def dimension_of(text):
        """The dimension a value conflict's row names, or None."""
        marker = "dimension "
        if marker not in text:
            return None
        try:
            return int(text.split(marker, 1)[1].split()[0])
        except ValueError:
            return None

    def check_conflicts(count, label):
        found = conflict_nodes()
        check(len(found) == count, "%s: the project holds %d conflicts (got %d)" % (label, count, len(found)))
        if count:
            check(bar_counts(count), "%s: the merge bar counts them (%r, %r)" % (label, app.mergeBarMode(), bar_count()))
        else:
            check(app.mergeBarMode() != "conflicts", "%s: the merge bar counts no conflict (%r)" % (label, app.mergeBarMode()))

    def steps():
        gt.section("templates")
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()

        v1 = os.path.join(gt.OUT, "m104_template_v1.ntpz")
        v2 = os.path.join(gt.OUT, "m104_template_v2.ntpz")
        shot = os.path.join(gt.OUT, "m104_shot.ntpz")
        first = app.createNode(BLUR)
        require(first is not None, "create Blur1", gt.plugin_problem(BLUR))
        first.setScriptName("Blur1")
        second = app.createNode(BLUR)
        require(second is not None, "create Blur2", gt.plugin_problem(BLUR))
        second.setScriptName("Blur2")
        second.setPosition(0, 200)
        require(second.connectInput(0, first), "connect Blur1 to Blur2")
        base_size = size_of(first)
        require(app.saveProjectAs(v1), "save template version 1")
        first.getParam(SIZE).set(SUPERVISOR_SIZE, SUPERVISOR_SIZE)
        require(app.saveProjectAs(v2), "save template version 2")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)

        gt.section("update")
        key = app.importTemplateAsUndoStep(v1)
        require(bool(key), "import template version 1")
        yield ("sleep", SETTLE_MS)
        blur1 = app.getNode("Blur1")
        blur2 = app.getNode("Blur2")
        require(blur1 is not None and blur2 is not None, "the import created Blur1 and Blur2")
        blur1.getParam(SIZE).set(ARTIST_SIZE, ARTIST_SIZE)
        check(not app.isMergeConflictBadgeShown(blur1), "Blur1 has no conflict badge before the update")
        check(app.mergeBarMode() == "none", "the merge bar is hidden before the update (%r)" % app.mergeBarMode())
        pan_away(blur1)
        report("NOTE Blur1 framed before the update: %r" % framed(blur1))

        # The versions are plain scripts, not published versions of the template.
        status = app.updateFromTemplate(key, v2, True)
        require(status == "updated", "the update to version 2 merges (got %r)" % status)
        count = len(app.getMergeConflicts())
        require(count > 0, "the update to version 2 raises conflicts (got %d)" % count)
        ok = yield ("until", lambda: bar_counts(count), POLL_TIMEOUT_S)
        check(ok, "the merge bar counts the conflict after the update (%r, %r)" % (app.mergeBarMode(), bar_count()))
        check(framed(blur1), "the update frames Blur1, the first conflicted node")
        yield ("sleep", SETTLE_MS)
        check(QApplication.activeModalWidget() is None, "the update raises no modal dialog")
        gt.shot("m104_merge_conflicts_bar.png")
        yield from open_next_conflict("after the update")
        yield ("sleep", SETTLE_MS)
        check(count == 1, "the folded size raises one conflict for all its dimensions (got %d)" % count)
        check_conflicts(count, "after the update")
        check(all(n == "Blur1" for n in conflict_nodes()), "every conflict is on Blur1 (%r)" % (conflict_nodes(),))
        check(popover_rows()[:1] == [blur1.getScriptName()], "Next Conflict opens Blur1's popover (%r)" % (popover_rows(),))
        check(size_of(blur1) == (ARTIST_SIZE, ARTIST_SIZE), "the update kept the artist's size (%r)" % (size_of(blur1),))
        check(app.isMergeConflictBadgeShown(blur1), "Blur1 carries the conflict badge")
        check(not app.isMergeConflictBadgeShown(blur2), "Blur2 carries no conflict badge")
        gt.shot("m104_merge_conflicts.png")

        for side, expected in (("Theirs", SUPERVISOR_SIZE), ("Base", None), ("Mine", ARTIST_SIZE)):
            gt.section("resolve " + side)
            text = yield from open_popover(blur1, side)
            require(text is not None, "%s: Blur1's popover lists a conflict" % side)
            dim = dimension_of(text)
            report("NOTE %s: resolving %r" % (side, text))
            b = choice_button(side)
            require(b is not None and b.isEnabled(), "the popover offers " + side)
            b.click()
            QApplication.processEvents()
            yield ("sleep", SETTLE_MS)
            check_conflicts(count - 1, "after " + side)
            value = size_of(blur1)
            if "all dimensions" in text:
                want = base_size if expected is None else (expected, expected)
                check(all(abs(value[i] - want[i]) < 1e-9 for i in range(2)), "%s gives every dimension %r (got %r)" % (side, want, value))
            elif dim is not None:
                want = base_size[dim] if expected is None else expected
                check(abs(value[dim] - want) < 1e-9, "%s gives dimension %d %r (got %r)" % (side, dim, want, value))
                check(abs(value[1 - dim] - ARTIST_SIZE) < 1e-9, "%s leaves the other dimension alone (%r)" % (side, value))
            if undo("the %s resolution" % side):
                yield ("sleep", SETTLE_MS)
                check_conflicts(count, "after undoing " + side)
                check(size_of(blur1) == (ARTIST_SIZE, ARTIST_SIZE), "undoing %s restores the size (%r)" % (side, size_of(blur1)))
                check(app.isMergeConflictBadgeShown(blur1), "undoing %s keeps the badge" % side)

        gt.section("resolve all")
        yield from open_popover(blur1, "all")
        check(shown_widget(QPushButton, "mergePopoverTheirsForAll") is None and shown_widget(QPushButton, "mergePopoverOursForAll") is None,
              "Blur1's one conflict offers no Ours for All or Theirs for All")
        theirs = choice_button("Theirs")
        require(theirs is not None and theirs.isEnabled(), "Theirs on Blur1's only conflict")
        theirs.click()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check_conflicts(0, "after Theirs")
        check(size_of(blur1) == (SUPERVISOR_SIZE, SUPERVISOR_SIZE), "Theirs gives the template's size (%r)" % (size_of(blur1),))
        check(not app.isMergeConflictBadgeShown(blur1), "the badge goes away once every conflict is resolved")
        if undo("Theirs"):
            yield ("sleep", SETTLE_MS)
            check_conflicts(count, "after undoing Theirs")
            check(app.isMergeConflictBadgeShown(blur1), "undoing Theirs brings the badge back")

        gt.section("reopen")
        require(app.saveProjectAs(shot), "save the shot with its conflicts")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        check(len(conflict_nodes()) == 0, "the reset project holds no conflict")
        require(app.loadProject(shot) is not None, "reopen the shot")
        check(QApplication.activeModalWidget() is None, "opening a project with conflicts raises no modal dialog")
        ok = yield ("until", lambda: app.getNode("Blur1") is not None and len(conflict_nodes()) > 0, POLL_TIMEOUT_S)
        require(ok, "the reopened shot holds its conflicts")
        ok = yield ("until", lambda: bar_counts(count), POLL_TIMEOUT_S)
        check(ok, "the reopened shot's merge bar counts its conflicts (%r, %r)" % (app.mergeBarMode(), bar_count()))
        yield ("sleep", SETTLE_MS)
        check(QApplication.activeModalWidget() is None, "the conflicts are reported on the graph, not a modal dialog")
        yield from open_next_conflict("after reopening")
        check_conflicts(count, "after reopening")
        check(popover_rows()[:1] == [app.getNode("Blur1").getScriptName()], "Next Conflict opens the reopened Blur1's popover (%r)" % (popover_rows(),))
        check(app.isMergeConflictBadgeShown(app.getNode("Blur1")), "the reopened Blur1 carries the badge")
        theirs = choice_button("Theirs")
        require(theirs is not None and theirs.isEnabled(), "Theirs in the reopened shot")
        theirs.click()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check_conflicts(0, "after resolving the reopened conflicts")
        check(not app.isMergeConflictBadgeShown(app.getNode("Blur1")), "resolving the reopened conflicts clears the badge the load put on Blur1")

        gt.section("input templates")
        require(app.resetProject(), "reset the project for the input conflict")
        yield ("sleep", SETTLE_MS)
        in_v1 = os.path.join(gt.OUT, "m104_input_template_v1.ntpz")
        in_v2 = os.path.join(gt.OUT, "m104_input_template_v2.ntpz")
        first = app.createNode(BLUR)
        require(first is not None, "create Blur1", gt.plugin_problem(BLUR))
        first.setScriptName("Blur1")
        second = app.createNode(BLUR)
        require(second is not None, "create Blur2", gt.plugin_problem(BLUR))
        second.setScriptName("Blur2")
        second.setPosition(0, 200)
        require(second.connectInput(0, first), "connect Blur1 to Blur2")
        require(app.saveProjectAs(in_v1), "save the input template version 1")
        feed = app.createNode(BLUR)
        require(feed is not None, "create Blur3", gt.plugin_problem(BLUR))
        feed.setScriptName("Blur3")
        feed.setPosition(200, 100)
        second.disconnectInput(0)
        require(second.connectInput(0, feed), "connect Blur3 to Blur2")
        require(app.saveProjectAs(in_v2), "save the input template version 2")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)

        gt.section("input update")
        artist = app.createNode(BLUR)
        require(artist is not None, "create Artist", gt.plugin_problem(BLUR))
        artist.setScriptName("Artist")
        artist.setPosition(-200, 100)
        in_key = app.importTemplateAsUndoStep(in_v1)
        require(bool(in_key), "import the input template version 1")
        yield ("sleep", SETTLE_MS)
        blur2 = app.getNode("Blur2")
        require(blur2 is not None, "the import created Blur2")
        blur2.disconnectInput(0)
        require(blur2.connectInput(0, artist), "connect Artist to Blur2")
        status = app.updateFromTemplate(in_key, in_v2, True)
        require(status == "updated", "the input template's update merges (got %r)" % status)
        in_count = len(app.getMergeConflicts())
        require(in_count > 0, "the update raises the input conflict (got %d)" % in_count)
        ok = yield ("until", lambda: bar_counts(in_count), POLL_TIMEOUT_S)
        require(ok, "the merge bar counts the input conflict")
        yield ("sleep", SETTLE_MS)
        require(app.getNode("Blur3") is not None, "the update added Blur3")
        check(source_of(blur2) == "Artist", "the update kept the artist's input (%r)" % source_of(blur2))
        check(app.isMergeConflictBadgeShown(blur2), "Blur2 carries the conflict badge")

        gt.section("resolve input Theirs")
        check("Blur2" in conflict_nodes(), "the input conflict is on Blur2 (%r)" % (conflict_nodes(),))
        text = yield from open_popover(blur2, "input")
        require(text is not None, "Blur2's popover lists the input conflict")
        report("NOTE input: resolving %r" % text)
        b = choice_button("Theirs")
        require(b is not None and b.isEnabled(), "the popover offers Theirs for the input conflict")
        b.click()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check_conflicts(in_count - 1, "after the input Theirs")
        check(source_of(blur2) == "Blur3", "Theirs feeds Blur2 from Blur3 (%r)" % source_of(blur2))
        gt.shot("m104_merge_conflicts_input.png")
        if undo("the input Theirs resolution"):
            yield ("sleep", SETTLE_MS)
            check_conflicts(in_count, "after undoing the input Theirs")
            check(source_of(blur2) == "Artist", "undoing Theirs feeds Blur2 from Artist again (%r)" % source_of(blur2))
            check(app.isMergeConflictBadgeShown(blur2), "undoing the input Theirs keeps the badge")

        gt.section("scripting import")
        # The input section left the project modified; saving it first keeps the reset from asking
        # a modal "save changes?" question that nothing in this script answers.
        require(app.saveProjectAs(os.path.join(gt.OUT, "m104_input_shot.ntpz")), "save the project so the reset asks nothing")
        require(app.resetProject(), "reset the project for the scripting import")
        yield ("sleep", SETTLE_MS)
        undo_before = undo_text()
        effects = app.importTemplate(v1)
        check(isinstance(effects, list), "app.importTemplate returns a list in the GUI (%r)" % (effects,))
        names = sorted(e.getScriptName() for e in effects if isinstance(e, NatronEngine.Effect))
        check(names == ["Blur1", "Blur2"], "app.importTemplate returns the created Effects (%r)" % (names,))
        into_root = app.importTemplate(v1, app)
        check(isinstance(into_root, list) and len(into_root) == 2,
              "app.importTemplate takes a group in the GUI and returns its Effects (%r)" % (into_root,))
        yield ("sleep", SETTLE_MS)
        check(undo_text() == undo_before, "app.importTemplate pushes no undo step of its own (%r, was %r)" % (undo_text(), undo_before))
        raised = None
        try:
            app.importTemplate(os.path.join(gt.OUT, "m104_missing_template.ntpz"))
        except RuntimeError as e:
            raised = str(e)
        check(raised is not None, "app.importTemplate raises RuntimeError for a missing file in the GUI")
        check(QApplication.activeModalWidget() is None, "a failed scripting import raises no modal dialog")

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
