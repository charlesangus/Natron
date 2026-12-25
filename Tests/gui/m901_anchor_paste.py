"""A GUI test of copy, cut, paste and duplicate with Anchor, Link and Local Link nodes: a Link pasted
alone reconnects to its anchor, an Anchor copied alone pastes as a Link to it, a cut Anchor keeps its
anchorId and its links, an Anchor pasted with its Link gets a new anchorId and the Link follows it, a Local
Link pasted alone reconnects to its source, duplicating an Anchor alone makes a Link, Group From Selection
keeps the anchorId, and a Link pasted into a new project connects by anchor name while a Local Link pasted
there stays disconnected and warns. The pastes and the duplicate are undone and redone as one step.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m901-paste/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m901_anchor_paste.py <AppImage or build/fast/App/Natron>'

Shots: m901_1_link_pasted.png, m901_2_anchor_pasted_as_link.png, m901_3_anchor_cut_pasted.png,
m901_4_anchor_and_link_pasted.png, m901_5_local_link_pasted.png, m901_6_link_pasted_new_project.png,
m901_7_anchor_duplicated.png, m901_8_group_from_selection.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 280

ANCHOR_ID = "fr.inria.built-in.Anchor"
LINK_ID = "fr.inria.built-in.Link"
LOCAL_LINK_ID = "fr.inria.built-in.LocalLink"
DOT_ID = "Dot"
GROUP_ID = "Group"

PLATE_STEM = "plate"
PLATE_COLOUR = (180, 70, 30)
ANCHOR_NAME = "Plate"

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QColor, QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QDialog, QDialogButtonBox, QLineEdit, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible() and gt.class_name(w) == "Gui":
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def activate():
        """Typing into a panel or a dialog leaves the main window inactive, which drops shortcuts and
        graph clicks."""
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        root_graph().setFocus()
        QApplication.processEvents()

    def edit_menu_action(prefix):
        win = main_window()
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def undo():
        a = edit_menu_action("undo")
        require(a is not None and a.isEnabled(), "an enabled undo action is in the Edit menu")
        a.trigger()
        QApplication.processEvents()

    def redo():
        a = edit_menu_action("redo")
        require(a is not None and a.isEnabled(), "an enabled redo action is in the Edit menu")
        a.trigger()
        QApplication.processEvents()

    def children(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def value(node, name):
        p = node.getParam(name)
        return p.getValue() if p is not None else None

    def select(*nodes):
        app.clearSelection()
        app.setSelection(list(nodes))
        QApplication.processEvents()

    def frame_graph():
        QApplication.processEvents()
        graph = root_graph()
        if graph is not None:
            try:
                QMetaObject.invokeMethod(graph, "centerOnAllNodes")
            except Exception:
                report("NOTE could not centre the graph on its nodes")
        QApplication.processEvents()

    # ---- the Anchor dialog --------------------------------------------------------------------

    def find_dialog(title):
        for w in QApplication.topLevelWidgets():
            try:
                if isinstance(w, QDialog) and w.isVisible() and w.windowTitle() == title:
                    return w
            except RuntimeError:
                continue
        return None

    def dialog_name(title):
        d = find_dialog(title)
        return d.findChildren(QLineEdit)[0].text() if d is not None else None

    def dialog_set_name(title, text):
        d = find_dialog(title)
        field = d.findChildren(QLineEdit)[0]
        field.setText(text)
        QApplication.processEvents()

    def dialog_press(title, button):
        d = find_dialog(title)
        box = d.findChildren(QDialogButtonBox)[0]
        box.button(button).click()
        QApplication.processEvents()

    def run_command(slot, title, shortcut=None):
        """Starts a graph command and waits for its dialog; a shortcut, when given, is tried first."""
        yield from activate()
        graph = root_graph()
        if shortcut is not None:
            QTest.keyClick(graph, shortcut[0], shortcut[1])
            ok = yield ("until", lambda: find_dialog(title) is not None, 3.0)
            check(ok, "the shortcut opens the %r dialog" % title)
            if ok:
                return True
        QMetaObject.invokeMethod(graph, slot)
        ok = yield ("until", lambda: find_dialog(title) is not None, 5.0)
        require(ok, "the %r dialog opens" % title)
        return False

    def create_anchor_on(node, name=None, shortcut=None):
        """Create Anchor on node, accepting the suggestion or typing name; returns the final name."""
        select(node)
        yield from run_command("createAnchor", "Create Anchor", shortcut)
        suggested = dialog_name("Create Anchor")
        if name is not None:
            dialog_set_name("Create Anchor", name)
        final = name if name is not None else suggested
        dialog_press("Create Anchor", QDialogButtonBox.Ok)
        ok = yield ("until", lambda: app.getNode(final) is not None and find_dialog("Create Anchor") is None, POLL_TIMEOUT_S)
        require(ok, "the anchor %s exists" % final)
        yield ("sleep", SETTLE_MS)
        return suggested


    def ids(plugin_id):
        return set(n.getScriptName() for n in children(plugin_id))

    def make_plate():
        folder = os.path.join(gt.OUT, "m901-plate")
        if not os.path.isdir(folder):
            os.makedirs(folder)
        path = os.path.join(folder, "%s_v001.png" % PLATE_STEM)
        image = QImage(512, 512, QImage.Format_RGB32)
        image.fill(QColor(*PLATE_COLOUR))
        require(image.save(path), "wrote the plate image")
        return path

    def input_name(node):
        src = node.getInput(0)
        return src.getScriptName() if src is not None else None

    def lay_out(names, x, y):
        """Moves the pasted nodes apart from the originals so the screenshot shows each one."""
        for i, name in enumerate(sorted(names)):
            n = app.getNode(name)
            if n is not None:
                n.setPosition(x + i * 160, y)
        QApplication.processEvents()

    def copy_selection():
        yield from activate()
        QTest.keyClick(root_graph(), Qt.Key_C, Qt.ControlModifier)
        QMetaObject.invokeMethod(root_graph(), "copySelectedNodes")
        QApplication.processEvents()
        yield ("sleep", 200)

    def cut_selection(names):
        """Cuts the selection and waits until every node in names is gone."""
        yield from activate()
        QTest.keyClick(root_graph(), Qt.Key_X, Qt.ControlModifier)
        ok = yield ("until", lambda: all(app.getNode(n) is None for n in names), 3.0)
        if not ok:
            QMetaObject.invokeMethod(root_graph(), "cutSelectedNodes")
            ok = yield ("until", lambda: all(app.getNode(n) is None for n in names), 5.0)
        require(ok, "the cut removed %r" % (sorted(names),))
        yield ("sleep", SETTLE_MS)

    def paste(expect_new):
        """Pastes with nothing selected and returns the script names of the nodes it added; the shortcut
        is tried first, then the slot."""
        select()
        yield from activate()
        before = set(n.getScriptName() for n in app.getChildren())

        def added():
            return set(n.getScriptName() for n in app.getChildren()) - before

        QTest.keyClick(root_graph(), Qt.Key_V, Qt.ControlModifier)
        ok = yield ("until", lambda: len(added()) >= expect_new, 3.0)
        if not ok:
            QMetaObject.invokeMethod(root_graph(), "pasteNodeClipBoards")
            ok = yield ("until", lambda: len(added()) >= expect_new, 5.0)
        require(ok, "the paste added %d node(s) (got %r)" % (expect_new, sorted(added())))
        yield ("sleep", SETTLE_MS)
        return added()

    def all_names():
        return set(n.getScriptName() for n in app.getChildren())

    def check_undo_redo(names, anchor, what):
        """Undoes the step that added names and checks they are gone and anchor is unchanged, then
        redoes it and checks they are back and fed by anchor."""
        names = set(names)
        anchor_id = value(app.getNode(anchor), "anchorId")
        yield from activate()
        undo()
        ok = yield ("until", lambda: not (names & all_names()), 5.0)
        check(ok, "undo removed the %s in one step (%r)" % (what, sorted(names)))
        check(anchor in ids(ANCHOR_ID) and value(app.getNode(anchor), "anchorId") == anchor_id,
              "undo left the anchor %s and its anchorId as they were" % anchor)
        yield from activate()
        redo()
        ok = yield ("until", lambda: names <= all_names() and all(input_name(app.getNode(n)) == anchor for n in names), 5.0)
        check(ok, "redo brought back the %s, fed by %s" % (what, anchor))
        yield ("sleep", SETTLE_MS)

    def new_link_to(added, anchor):
        """The one Link among added that is fed by anchor, or None."""
        found = [n for n in added if app.getNode(n).getPluginID() == LINK_ID and input_name(app.getNode(n)) == anchor]
        return app.getNode(found[0]) if len(found) == 1 else None

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("setup")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        read = app.createReader(make_plate(), None, props)
        require(read is not None, "create a Read of the plate")
        read.setPosition(0, 0)
        read_name = read.getScriptName()
        grade = app.createNode("Grade", -1, None, props)
        require(grade is not None, "create a Grade", gt.plugin_problem("Grade"))
        grade.setPosition(700, 0)
        require(grade.connectInput(0, read), "the Read feeds the Grade")
        grade_name = grade.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(read_name), name=ANCHOR_NAME)
        anchor = app.getNode(ANCHOR_NAME)
        anchor_id = value(anchor, "anchorId")
        require(bool(anchor_id), "the anchor has an anchorId")
        require(len(children(LINK_ID)) == 1, "the anchor came with one link")
        link_name = children(LINK_ID)[0].getScriptName()
        check(input_name(app.getNode(link_name)) == ANCHOR_NAME, "the original link is fed by the anchor")
        frame_graph()

        gt.section("1 link copied and pasted alone")
        select(app.getNode(link_name))
        yield from copy_selection()
        added = yield from paste(1)
        pasted = new_link_to(added, ANCHOR_NAME)
        check(pasted is not None, "the pasted link is fed by the original anchor (added %r)" % (sorted(added),))
        if pasted is not None:
            check(value(pasted, "anchorId") == anchor_id, "the pasted link carries the anchor's id (got %r)" % (value(pasted, "anchorId"),))
            check(not (pasted.getPersistentMessage() or ""), "the pasted link has no warning (got %r)" % (pasted.getPersistentMessage(),))
        check(len(children(ANCHOR_ID)) == 1, "no second anchor appeared (found %d)" % len(children(ANCHOR_ID)))
        lay_out(added, 0, 400)
        frame_graph()
        gt.shot("m901_1_link_pasted.png")
        if pasted is not None:
            yield from check_undo_redo([pasted.getScriptName()], ANCHOR_NAME, "reconnected pasted link")

        gt.section("2 anchor copied alone becomes a link")
        links_before = ids(LINK_ID)
        select(app.getNode(ANCHOR_NAME))
        yield from copy_selection()
        added = yield from paste(1)
        check(len(children(ANCHOR_ID)) == 1, "no second anchor was made (found %d)" % len(children(ANCHOR_ID)))
        check(len(ids(LINK_ID) - links_before) == 1, "one new link was made (got %r)" % (sorted(ids(LINK_ID) - links_before),))
        pasted = new_link_to(added, ANCHOR_NAME)
        check(pasted is not None, "the new link is fed by the original anchor (added %r)" % (sorted(added),))
        if pasted is not None:
            check(value(pasted, "anchorId") == anchor_id, "the new link carries the anchor's id")
        lay_out(added, 300, 400)
        frame_graph()
        gt.shot("m901_2_anchor_pasted_as_link.png")
        if pasted is not None:
            yield from check_undo_redo([pasted.getScriptName()], ANCHOR_NAME, "link pasted from the anchor")

        gt.section("3 cut and pasted anchor moves")
        all_links = ids(LINK_ID)
        select(app.getNode(ANCHOR_NAME))
        yield from cut_selection([ANCHOR_NAME])
        # A node holding the anchor's name makes the pasted anchor land under another name, so only
        # the kept anchorId can join the links to it.
        decoy = app.createNode(DOT_ID, -1, None, props)
        require(decoy is not None, "create a Dot", gt.plugin_problem(DOT_ID))
        require(decoy.setScriptName(ANCHOR_NAME), "rename the Dot to %s" % ANCHOR_NAME)
        decoy.setPosition(0, 600)
        added = yield from paste(1)
        anchors = children(ANCHOR_ID)
        check(len(anchors) == 1 and added == set(a.getScriptName() for a in anchors),
              "the paste restored exactly the one anchor (added %r)" % (sorted(added),))
        if anchors:
            moved = anchors[0]
            require(moved.getScriptName() != ANCHOR_NAME,
                    "the moved anchor landed under another name than the links know it by (got %r)" % (moved.getScriptName(),))
            check(value(moved, "anchorId") == anchor_id, "the cut anchor kept its anchorId (got %r)" % (value(moved, "anchorId"),))
            # Paste restores inputs only between pasted nodes, as for any node, so the Read left
            # outside the clipboard no longer feeds the anchor.
            check(input_name(moved) is None,
                  "the moved anchor lost its outside input like any pasted node (got %r)" % (input_name(moved),))
            moved_name = moved.getScriptName()
            ok = yield ("until", lambda: all(input_name(app.getNode(n)) == moved_name for n in all_links), 10.0)
            check(ok, "every link stays connected to the moved anchor")
            for n in sorted(all_links):
                check(not (app.getNode(n).getPersistentMessage() or ""),
                      "link %s has no warning after the move (got %r)" % (n, app.getNode(n).getPersistentMessage()))
            lay_out(added, 0, 200)
        frame_graph()
        gt.shot("m901_3_anchor_cut_pasted.png")
        decoy.destroy(False)
        QApplication.processEvents()
        anchor_name = children(ANCHOR_ID)[0].getScriptName()

        gt.section("4 anchor and link copied together")
        old_links = ids(LINK_ID)
        select(app.getNode(anchor_name), app.getNode(link_name))
        yield from copy_selection()
        added = yield from paste(2)
        new_anchors = [n for n in added if app.getNode(n).getPluginID() == ANCHOR_ID]
        new_links = [n for n in added if app.getNode(n).getPluginID() == LINK_ID]
        check(len(new_anchors) == 1 and len(new_links) == 1, "one anchor and one link were pasted (added %r)" % (sorted(added),))
        if len(new_anchors) == 1 and len(new_links) == 1:
            new_anchor = app.getNode(new_anchors[0])
            new_link = app.getNode(new_links[0])
            new_id = value(new_anchor, "anchorId")
            check(bool(new_id) and new_id != anchor_id, "the pasted anchor has a different anchorId (%r against %r)" % (new_id, anchor_id))
            check(input_name(new_link) == new_anchors[0], "the pasted link is fed by the pasted anchor (got %r)" % (input_name(new_link),))
            check(value(new_link, "anchorId") == new_id, "the pasted link carries the new anchorId (got %r)" % (value(new_link, "anchorId"),))
            check(value(app.getNode(anchor_name), "anchorId") == anchor_id, "the original anchor keeps its anchorId")
            check(all(input_name(app.getNode(n)) == anchor_name for n in old_links),
                  "the original links still follow the original anchor")
        lay_out(added, 600, 400)
        frame_graph()
        gt.shot("m901_4_anchor_and_link_pasted.png")

        gt.section("5 local link copied and pasted alone")
        select(app.getNode(grade_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createLocalLink")
        ok = yield ("until", lambda: len(children(LOCAL_LINK_ID)) == 1, 5.0)
        require(ok, "Create Local Link made a Local Link")
        yield ("sleep", SETTLE_MS)
        local_name = children(LOCAL_LINK_ID)[0].getScriptName()
        select(app.getNode(local_name))
        yield from copy_selection()
        added = yield from paste(1)
        pasted = [app.getNode(n) for n in added if app.getNode(n).getPluginID() == LOCAL_LINK_ID]
        check(len(pasted) == 1, "a local link was pasted (added %r)" % (sorted(added),))
        if pasted:
            check(input_name(pasted[0]) == grade_name, "the pasted local link is fed by the Grade (got %r)" % (input_name(pasted[0]),))
            check(not (pasted[0].getPersistentMessage() or ""), "the pasted local link has no warning (got %r)" % (pasted[0].getPersistentMessage(),))
        lay_out(added, 900, 300)
        frame_graph()
        gt.shot("m901_5_local_link_pasted.png")

        gt.section("7 duplicate")
        links_before = ids(LINK_ID)
        anchors_before = ids(ANCHOR_ID)
        select(app.getNode(anchor_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "duplicateSelectedNodes")
        ok = yield ("until", lambda: len(ids(LINK_ID) - links_before) == 1, 5.0)
        check(ok, "duplicating an anchor alone made a link")
        yield ("sleep", SETTLE_MS)
        check(ids(ANCHOR_ID) == anchors_before, "duplicating an anchor alone made no second anchor")
        made = ids(LINK_ID) - links_before
        dup = new_link_to(made, anchor_name)
        check(dup is not None, "the duplicate link is fed by the anchor (made %r)" % (sorted(made),))
        lay_out(made, 450, 200)
        frame_graph()
        gt.shot("m901_7_anchor_duplicated.png")
        if dup is not None:
            yield from check_undo_redo([dup.getScriptName()], anchor_name, "link made by the duplicate")

        gt.section("8 group from selection")
        groups_before = ids(GROUP_ID)
        # The anchor pasted in section 4 still feeds its own link, which grouping must leave alone.
        root_sources = dict((n, input_name(app.getNode(n))) for n in ids(LINK_ID))
        root_links = set(n for n, src in root_sources.items() if src == anchor_name)
        other_links = dict((n, src) for n, src in root_sources.items() if src != anchor_name)
        require(link_name in root_links, "the grouped link follows the anchor before grouping (got %r)" % (root_sources.get(link_name),))
        select(app.getNode(anchor_name), app.getNode(link_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createGroupFromSelection")
        ok = yield ("until", lambda: len(ids(GROUP_ID) - groups_before) == 1 and anchor_name not in ids(ANCHOR_ID), 5.0)
        require(ok, "Group From Selection made a Group in place of the anchor")
        yield ("sleep", SETTLE_MS)
        group = app.getNode(sorted(ids(GROUP_ID) - groups_before)[0])
        inner_anchors = [n for n in group.getChildren() if n.getPluginID() == ANCHOR_ID]
        inner_links = [n for n in group.getChildren() if n.getPluginID() == LINK_ID]
        check(len(inner_anchors) == 1 and len(inner_links) == 1,
              "the Group holds the anchor and its link (%d, %d)" % (len(inner_anchors), len(inner_links)))
        if inner_anchors:
            check(value(inner_anchors[0], "anchorId") == anchor_id,
                  "the grouped anchor kept its anchorId (%r against %r)" % (value(inner_anchors[0], "anchorId"), anchor_id))
        if inner_anchors and inner_links:
            check(input_name(inner_links[0]) == inner_anchors[0].getScriptName(), "the grouped link is fed by the grouped anchor")
            check(value(inner_links[0], "anchorId") == anchor_id, "the grouped link carries the kept anchorId")
        frame_graph()
        gt.shot("m901_8_group_from_selection.png")
        yield from activate()
        undo()
        ok = yield ("until", lambda: anchor_name in ids(ANCHOR_ID) and not (ids(GROUP_ID) - groups_before), 5.0)
        check(ok, "undo put the anchor back in place of the Group")
        check(value(app.getNode(anchor_name), "anchorId") == anchor_id, "undo left the anchor its anchorId")
        ok = yield ("until", lambda: all(input_name(app.getNode(n)) == anchor_name for n in root_links), 5.0)
        check(ok, "after the undo every link is fed by the anchor again (%r)"
              % (sorted((n, input_name(app.getNode(n))) for n in root_links),))
        check(all(input_name(app.getNode(n)) == src for n, src in other_links.items()),
              "after the undo the other links keep their sources (%r)" % (sorted(other_links.items()),))
        yield ("sleep", SETTLE_MS)

        gt.section("6 link and local link pasted into a new project")
        select(app.getNode(link_name), app.getNode(local_name))
        yield from copy_selection()
        copied_name = anchor_name
        require(app.saveProjectAs(os.path.join(gt.OUT, "m901_source.ntpz")), "save, so the reset does not ask to save")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the root graph is up after the reset")
        gt.close_all_panels()
        check(len(app.getChildren()) == 0, "the new project is empty (found %d nodes)" % len(app.getChildren()))
        constant = app.createNode("Constant", -1, None, props)
        require(constant is not None, "create a Constant", gt.plugin_problem("Constant"))
        constant.setPosition(0, 0)
        # A node of the Local Link's source name is another node in another project.
        other_grade = app.createNode("Grade", -1, None, props)
        require(other_grade is not None, "create a Grade in the new project", gt.plugin_problem("Grade"))
        if other_grade.getScriptName() != grade_name:
            require(other_grade.setScriptName(grade_name), "rename the new project's Grade to %s" % grade_name)
        other_grade.setPosition(700, 0)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(constant.getScriptName()), name=copied_name)
        target = app.getNode(copied_name)
        target_id = value(target, "anchorId")
        check(bool(target_id) and target_id != anchor_id, "the new project's anchor has its own anchorId (%r)" % (target_id,))
        added = yield from paste(2)
        pasted = [app.getNode(n) for n in added if app.getNode(n).getPluginID() == LINK_ID]
        check(len(pasted) == 1, "a link was pasted (added %r)" % (sorted(added),))
        locals_pasted = [app.getNode(n) for n in added if app.getNode(n).getPluginID() == LOCAL_LINK_ID]
        check(len(locals_pasted) == 1, "a local link was pasted (added %r)" % (sorted(added),))
        if locals_pasted:
            check(input_name(locals_pasted[0]) is None,
                  "the local link pasted into another project stays disconnected (got %r)" % (input_name(locals_pasted[0]),))
            warning = locals_pasted[0].getPersistentMessage() or ""
            check(("Source %s no longer exists" % grade_name) in warning,
                  "the local link pasted into another project warns its source is gone (got %r)" % (warning,))
        if pasted:
            check(input_name(pasted[0]) == copied_name, "the pasted link connected to the anchor of the same name (got %r)" % (input_name(pasted[0]),))
            check(value(pasted[0], "anchorId") == target_id, "the pasted link took the new project's anchorId (got %r)" % (value(pasted[0], "anchorId"),))
            check(not (pasted[0].getPersistentMessage() or ""), "the pasted link has no warning (got %r)" % (pasted[0].getPersistentMessage(),))
        lay_out(added, 300, 300)
        frame_graph()
        gt.shot("m901_6_link_pasted_new_project.png")

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
