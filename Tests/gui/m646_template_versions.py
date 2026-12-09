"""Template versions, end to end in the real application.

The supervisor selects Blur1 -> Blur2, chooses File > Define Template, names it grade, sets its
publish folder and presses Publish: grade_v001.ntpz is written. The artist imports version 1 into a
second project: the Template node is there at version 1, and clicking inside its hull selects the
members and the Template node, while a click deep inside the hull does not. The artist sets Blur2's size to 2 and puts Local, unconnected, where version 2's Blur3 lands. In a third project, version 1 is
imported again, Blur1's size set to 4, Blur3 added below Blur2 and put in the template with the
context menu's Add to Template, and Publish writes grade_v002.ntpz. Another template, other, is
defined and published from Python in its own folder.

Reopening the artist's project, the Template node shows version 2 as newer and offers both published
versions, newest first, as its Target Version; its knobs are in Template Info, Publishing, Template
Update and Members groups. Update to Latest first shows the update as the node graph's comparison and changes nothing;
the preview leaves Local, which the update moves out of Blur3's way, unmarked and marks Blur2,
whose size edit the update keeps, in the local green, which the merge bar counts. Apply Update on the merge bar takes Blur1's size
and Blur3 from version 2, puts Blur3 where its ghost was, pushes Local down so that no two nodes
overlap, keeps the artist's Blur2 size, raises no conflict, and shows a report of what it changed that is also written next to the
project. The report's Undo Update undoes the update, and the push, in one step and takes its entry out of the
report file; applying the update again and pressing OK closes the report. Running it again says the
template is up to date. Update To Target on version 1 previews an update that would remove Blur3,
tinted red and counted as removed; Use Ours on Blur3 moves it from the removed count to the kept
one, and clearing the preview changes nothing. Before that, Use Ours on Blur3's ghost in a fresh
Update to Latest preview fades the ghost, takes it out of the incoming count, and Apply Update
leaves Blur3 out, which Undo Update reverses. During the first preview, after Escape closes the
popover Next Change opened, N on the focused widget opens the rename editor on the template member
Blur1. With Blur2 and Blur3 deleted, the same preview to version 1 draws Blur2 as a ghost of a
local deletion the update keeps; Use Theirs on it brings Blur2 back and Apply Update keeps it. Pointing the publish folder elsewhere does not rescan the
versions until Refresh is pressed. Update from File... with other's file warns that it is
another template, and Cancel leaves the graph as it was. Remove from Template takes Blur3 out of the
hull, and Add to Template puts it back. Mid, put between Blur1 and Blur2, is in the hull without an
origin, and Remove from Template on it alone takes it out. A node made the node graph's way with a
member selected joins the template; the Template node's Remove Selected and Add Selected take it out
and put it back. A node made with nothing selected joins the template when it is placed inside the
hull, and not when it is placed outside. Deleting the Template node detaches the template: the hull
and the template actions are gone and the members stay. One undo brings the Template node, the hull
and the template actions back. Copying and pasting the Template node and its members makes a
second template with its own key, and with two templates a node outside both offers Add to Template
as a submenu naming each; undoing the paste leaves the original as it was.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m646_template_versions.py
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
DIALOG_TIMEOUT_S = 20.0
SETTLE_MS = 400
BLUR = "Blur"
SIZE = "size"
V2_SIZE = 4.0
ARTIST_SIZE = 2.0
PREVIEW_PICK_SIZE = 3.0
LOCAL = "Local"
TEMPLATE_ACTIONS = ("actionGraphUpdateToLatest", "actionGraphUpdateFromFile", "actionGraphCompareWithTemplateBase",
                    "actionGraphAddToTemplate", "actionGraphRemoveFromTemplate")

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import (QAbstractButton, QApplication, QDialog, QLabel, QLineEdit, QMainWindow, QMenu,
                                   QMessageBox, QPlainTextEdit, QPushButton)

    import guitest as gt
    from guitest import check, require

    _held = []

    def hold(obj):
        """Keeps a wrapper alive for the script's lifetime: child wrappers die with their parent's."""
        if obj is not None and not any(obj is h for h in _held):
            _held.append(obj)
        return obj

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return hold(w)
        return None

    def status_message():
        win = main_window()
        return win.statusBar().currentMessage() if win is not None and win.statusBar() is not None else ""

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = hold(gt.menu_of(act))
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

    def conflict_rows():
        return len(app.getMergeConflicts())

    def blur(name, x, y, source=None):
        node = app.createNode(BLUR)
        require(node is not None, "create " + name, gt.plugin_problem(BLUR))
        node.setScriptName(name)
        node.setPosition(x, y)
        if source is not None:
            require(node.connectInput(0, source), "connect %s to %s" % (source.getScriptName(), name))
        return node

    def size_of(node):
        param = node.getParam(SIZE)
        return (param.getValue(0), param.getValue(1))

    def source_of(node):
        source = node.getInput(0)
        return source.getScriptName() if source is not None else None

    def template_nodes():
        return [n for n in app.getChildren() if n.getPluginID() == "Template"]

    def template_node():
        found = template_nodes()
        return found[0] if len(found) == 1 else None

    def snapshot():
        """script name -> (plugin, size or None, input's script name) for every node."""
        state = {}
        for node in app.getChildren():
            size = size_of(node) if node.getParam(SIZE) is not None else None
            state[node.getScriptName()] = (node.getPluginID(), size, source_of(node) if node.getMaxInputCount() else None)
        return state

    def selected_names():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def modal_class():
        w = QApplication.activeModalWidget()
        return gt.class_name(w) if w is not None else None

    def later(fn, flag):
        """Runs fn from a timer, so this generator keeps running while fn blocks in a modal loop."""
        flag["done"] = False

        def fire():
            try:
                fn()
            finally:
                flag["done"] = True

        QTimer.singleShot(0, fire)

    def submit_open_dialog(path):
        dialog = QApplication.activeModalWidget()
        if dialog is None or gt.class_name(dialog) != "SequenceFileDialog":
            return False
        # The selection edit is created before the filter edit.
        edits = [w for w in dialog.findChildren(QLineEdit) if gt.class_name(w) == "LineEdit"]
        buttons = [b for b in dialog.findChildren(QAbstractButton) if b.text().replace("&", "") == "Open"]
        if not edits or not buttons:
            return False
        edits[0].setText(path)
        buttons[0].click()
        return True

    def wait_returned(flag, label):
        ok = yield ("until", lambda: flag["done"], DIALOG_TIMEOUT_S)
        require(ok, label + " returned", "modal is %r" % modal_class())
        yield ("sleep", SETTLE_MS)
        check(modal_class() is None, label + " leaves no dialog open (modal is %r)" % modal_class())

    def file_action(name):
        win = main_window()
        return win.findChild(QAction, name) if win is not None else None

    def through_file_dialog(name, path, label):
        """Triggers the File menu action called name and chooses path in its open dialog."""
        action = file_action(name)
        require(action is not None and action.isEnabled(), "the File menu has an enabled " + label)
        flag = {}
        later(action.trigger, flag)
        ok = yield ("until", lambda: modal_class() == "SequenceFileDialog", DIALOG_TIMEOUT_S)
        require(ok, label + " opens a file dialog", "modal is %r" % modal_class())
        require(submit_open_dialog(path), label + ": chose " + os.path.basename(path))
        yield from wait_returned(flag, label)

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def scene_click(view, scene_pos, button):
        view.centerOn(scene_pos)
        QApplication.processEvents()
        pos = QPointF(view.mapFromScene(scene_pos))
        port = view.viewport()
        glob = QPointF(port.mapToGlobal(pos))
        QApplication.sendEvent(port, QMouseEvent(QEvent.MouseButtonPress, pos, glob, button, button, Qt.NoModifier))
        QApplication.sendEvent(port, QMouseEvent(QEvent.MouseButtonRelease, pos, glob, button, Qt.NoButton, Qt.NoModifier))

    def centre_of(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return QPointF(x + w / 2.0, y + h / 2.0)

    def open_graph_menu(name, label, select):
        """Right-clicks node name from a timer and returns (flag, menu) once the context menu is up;
        the flag is set when the menu's action has returned. With select False the selection is
        kept, and must hold name."""
        node = app.getNode(name)
        require(node is not None, label + ": " + name + " exists")
        if select:
            app.selectNode(node, True)
        view = graph_view()
        require(view is not None, label + ": the node graph is up")
        flag = {}
        later(lambda: scene_click(view, centre_of(node), Qt.RightButton), flag)
        ok = yield ("until", lambda: isinstance(QApplication.activePopupWidget(), QMenu), DIALOG_TIMEOUT_S)
        require(ok, label + ": right-clicking " + name + " opens the node graph's menu")
        return flag, hold(QApplication.activePopupWidget())

    def menu_names(name, label):
        """The object names of the context menu's actions on node name, closing the menu."""
        flag, menu = yield from open_graph_menu(name, label, True)
        names = [a.objectName() for a in menu.actions() if a.objectName()]
        menu.close()
        yield from wait_returned(flag, label)
        return names

    def pick(menu, action_name, label):
        found = [a for a in menu.actions() if a.objectName() == action_name]
        if not found:
            menu.close()
        require(len(found) == 1 and found[0].isEnabled(), label + ": the menu has an enabled " + action_name,
                "items %r" % [a.text() for a in menu.actions()])
        menu.setActiveAction(found[0])
        QApplication.sendEvent(menu, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))

    def graph_menu(name, action_name, label, select=True):
        """Right-clicks node name in the node graph and picks the context-menu action action_name."""
        flag, menu = yield from open_graph_menu(name, label, select)
        pick(menu, action_name, label)
        yield from wait_returned(flag, label)

    def click_hull(label):
        """Left-clicks just left of Blur1, inside the template's hull but on no node or edge. Blur's
        unconnected mask stub sticks out of its right side: a click there grabs that arrow and
        picks it up, and the picked-up arrow swallows the next click in the graph."""
        view = graph_view()
        require(view is not None, label + ": the node graph is up")
        blur1 = app.getNode("Blur1")
        x, y = blur1.getPosition()
        w, h = blur1.getSize()
        app.clearSelection()
        QApplication.processEvents()
        scene_click(view, QPointF(x - 9.0, y + h / 2.0), Qt.LeftButton)
        QApplication.processEvents()

    def hull_selection(label):
        click_hull(label)
        yield ("sleep", SETTLE_MS)
        return selected_names()

    def press(param_name, label):
        tpl = template_node()
        require(tpl is not None, label + ": the project has one Template node")
        button = tpl.getParam(param_name)
        require(button is not None, label + ": the Template node has " + param_name)
        button.trigger()
        QApplication.processEvents()

    def send_key(widget, key, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, modifiers))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, modifiers))
        QApplication.processEvents()

    def deep_click_selection(label):
        """Left-clicks inside the hull between Blur1 and Blur2, right of the edge joining them and
        further than the hull's padding from its outline, with Blur2 selected first."""
        view = graph_view()
        require(view is not None, label + ": the node graph is up")
        blur1 = app.getNode("Blur1")
        blur2 = app.getNode("Blur2")
        x, y = blur1.getPosition()
        w, h = blur1.getSize()
        _, y2 = blur2.getPosition()
        app.setSelection([blur2])
        QApplication.processEvents()
        scene_click(view, QPointF(x + 0.75 * w, (y + h + y2) / 2.0), Qt.LeftButton)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        return selected_names()

    def shown_widget(cls, name):
        """The visible widget of class cls called name, or None: the popover deletes its rows'
        widgets only once events run."""
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def default_cell(name):
        """Which of the popover row's value cells is highlighted as the pick: "ours", "theirs", or
        a description of what was found."""
        ours = shown_widget(QLabel, "mergePopoverOurs_" + name)
        theirs = shown_widget(QLabel, "mergePopoverTheirs_" + name)
        if ours is None or theirs is None:
            return "missing"
        marked = [side for side, cell in (("ours", ours), ("theirs", theirs)) if cell.property("mergeDefault")]
        return marked[0] if len(marked) == 1 else repr(marked)

    def open_ghost_popover(index, name, label):
        """Clicks the change badge of the ghost at index and waits for name's popover."""
        view = graph_view()
        require(view is not None, label + ": the node graph is up")
        badge = app.getDiffGhostBadgeRect(index)
        require(badge.x2 > badge.x1 and badge.y2 > badge.y1, label + ": the ghost draws a change badge")
        scene_click(view, QPointF((badge.x1 + badge.x2) / 2.0, (badge.y1 + badge.y2) / 2.0), Qt.LeftButton)
        QApplication.processEvents()
        ok = yield ("until", lambda: list(app.getMergePopoverRows())[:1] == [name], POLL_TIMEOUT_S)
        require(ok, label + ": clicking the ghost's badge opens " + name + "'s popover",
                "rows %r" % list(app.getMergePopoverRows()))

    def rename_dialog():
        found = [w for w in gt.widgets_of("EditNodeNameDialog") if w.isVisible()]
        return hold(found[0]) if found else None

    def rename_on_focus(label, name):
        """Types N on the widget that has the keyboard focus, as the keyboard does, with name the
        only selected node, and checks that the rename editor opens on it; Escape then closes it
        without renaming."""
        win = main_window()
        win.activateWindow()
        yield ("until", lambda: win.isActiveWindow(), 10.0)
        win = None
        focus = QApplication.focusWidget()
        gt.report("NOTE %s: the focus is on %s %r" % (label, gt.class_name(focus) if focus is not None else None,
                                                       focus.objectName() if focus is not None else None))
        if not check(focus is not None, label + ": a widget has the keyboard focus"):
            return
        send_key(focus, Qt.Key_N)
        focus = None
        ok = yield ("until", lambda: rename_dialog() is not None, POLL_TIMEOUT_S)
        if not check(ok, label + ": N opens the rename editor on " + name):
            return
        fields = rename_dialog().findChildren(QLineEdit)
        check(len(fields) == 1 and fields[0].text() == name, label + ": the rename editor starts from %s (%r)"
              % (name, [f.text() for f in fields]))
        fields = None
        send_key(rename_dialog(), Qt.Key_Escape)
        ok = yield ("until", lambda: rename_dialog() is None, POLL_TIMEOUT_S)
        check(ok, label + ": Escape closes the rename editor")
        check(app.getNode(name) is not None, label + ": Escape leaves " + name + " named as it was")

    def close_popovers():
        for popover in [w for w in QApplication.allWidgets() if w.objectName() == "MergePopover" and w.isVisible()]:
            send_key(popover, Qt.Key_Escape)

    def apply_update_button():
        """The merge bar's Apply Update button that is shown, or None. Looked up afresh each time
        so no wrapper outlives a yield."""
        win = main_window()
        if win is None:
            return None
        shown = [b for b in win.findChildren(QPushButton, "mergeBarApplyUpdate") if b.isVisible()]
        return shown[0] if len(shown) == 1 else None

    def merge_bar_counts():
        """The texts of the merge bar's counts that are shown, or None."""
        win = main_window()
        if win is None:
            return None
        names = ("mergeBarIncomingCount", "mergeBarAddedCount", "mergeBarChangedCount", "mergeBarRemovedCount", "mergeBarKeptCount")
        shown = [label.text() for name in names for label in win.findChildren(QLabel, name) if label.isVisible()]
        return shown or None

    def kept_count():
        """The number the merge bar shows as kept, or None."""
        found = [c for c in (merge_bar_counts() or []) if c.endswith(" kept")]
        return int(found[0].split()[0]) if len(found) == 1 else None

    def report_text():
        """The text of the update report window when it is shown, else None."""
        win = main_window()
        dialog = win.findChild(QDialog, "templateUpdateReportDialog") if win is not None else None
        if dialog is None or not dialog.isVisible():
            return None
        text = dialog.findChild(QPlainTextEdit, "templateUpdateReportText")
        return text.toPlainText() if text is not None else ""

    def report_button(name):
        """The update report's button name when the report is shown, else None."""
        win = main_window()
        dialog = win.findChild(QDialog, "templateUpdateReportDialog") if win is not None else None
        if dialog is None or not dialog.isVisible():
            return None
        return dialog.findChild(QPushButton, name)

    def explain_preview(names):
        """Reports what the pending preview shows: every node's tint, the merge bar's counts, the
        merge conflicts and the popover rows of each node in names."""
        gt.report("INFO tints: %r" % sorted((n.getScriptName(), n.getLabel(), str(app.getDiffTint(n))) for n in app.getChildren()))
        gt.report("INFO merge bar: %r, counts %r" % (app.mergeBarMode(), merge_bar_counts()))
        gt.report("INFO conflicts: %r" % (app.getMergeConflicts(),))
        for name in names:
            node = app.getNode(name)
            if node is None:
                gt.report("INFO no node %s" % name)
                continue
            opened = app.openMergePopover(node)
            yield ("sleep", SETTLE_MS)
            rows = [str(r) for r in app.getMergePopoverRows()]
            gt.report("INFO popover of %s (opened %r): %r" % (name, opened, rows))
            for w in QApplication.allWidgets():
                try:
                    if w.objectName() == "MergePopover" and w.isVisible():
                        QApplication.sendEvent(w, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
                except RuntimeError:
                    continue
            QApplication.processEvents()

    def target_options():
        target = template_node().getParam("targetVersion")
        return [target.getOption(i) for i in range(target.getNumOptions())]

    def open_template_panel():
        """Opens the Template node's settings panel on its own."""
        gt.close_all_panels()
        app.selectNode(template_node(), True)
        QApplication.processEvents()
        view = graph_view()
        if view is not None:
            QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        yield ("sleep", SETTLE_MS)

    def close_report():
        win = main_window()
        dialog = win.findChild(QDialog, "templateUpdateReportDialog") if win is not None else None
        if dialog is not None:
            dialog.close()
        QApplication.processEvents()

    def membership_menu(name, label):
        """(Has Add to Template, has Remove from Template) in the context menu of node name, with
        the selection kept."""
        flag, menu = yield from open_graph_menu(name, label, False)
        names = [a.objectName() for a in menu.actions() if a.objectName()]
        menu.close()
        yield from wait_returned(flag, label)
        return ("actionGraphAddToTemplate" in names, "actionGraphRemoveFromTemplate" in names)

    def rect_of(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return (x, y, w, h)

    def overlapping_pairs():
        rects = [(n.getScriptName(), rect_of(n)) for n in app.getChildren() if n.getPluginID() != "Backdrop"]
        found = []
        for i, (a_name, (ax, ay, aw, ah)) in enumerate(rects):
            for b_name, (bx, by, bw, bh) in rects[i + 1:]:
                if ax < bx + bw and bx < ax + aw and ay < by + bh and by < ay + ah:
                    found.append((a_name, b_name))
        return found

    def save_and_reset(path, label):
        require(app.saveProjectAs(path), "save " + label)
        require(app.resetProject(), "reset the project after " + label)

    def steps():
        gt.section("templates")
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()

        publish_dir = os.path.join(gt.OUT, "m646_templates")
        other_dir = os.path.join(gt.OUT, "m646_other")
        v1 = os.path.join(publish_dir, "grade_v001.ntpz")
        v2 = os.path.join(publish_dir, "grade_v002.ntpz")
        other_v1 = os.path.join(other_dir, "other_v001.ntpz")
        artist = os.path.join(gt.OUT, "m646_artist.ntpz")
        report_path = os.path.join(gt.OUT, "m646_artist_template_updates.txt")
        if os.path.exists(report_path):
            os.remove(report_path)
        for folder in (publish_dir, other_dir):
            os.makedirs(folder, exist_ok=True)
        # Publish refuses to write over or below the versions an earlier run left in the folder.
        for path in (v1, v2, other_v1):
            if os.path.exists(path):
                os.remove(path)

        gt.section("define and publish version 1")
        first = blur("Blur1", 0, 0)
        blur("Blur2", 0, 200, first)
        app.setSelection([app.getNode("Blur1"), app.getNode("Blur2")])
        action = file_action("actionDefineTemplate")
        require(action is not None and action.isEnabled(), "the File menu has an enabled Define Template")
        action.trigger()
        ok = yield ("until", lambda: template_node() is not None, POLL_TIMEOUT_S)
        require(ok, "File > Define Template makes a Template node")
        check(modal_class() is None, "Define Template opens no dialog (modal is %r)" % modal_class())
        tpl = template_node()
        check(tpl.getParam("version").getValue() == 0, "the defined template is unpublished (%r)" % tpl.getParam("version").getValue())
        tpl.getParam("templateName").setValue("grade")
        tpl.getParam("publishDir").setValue(publish_dir)
        undo_before = edit_menu_action("undo")
        undo_before = (undo_before.text(), undo_before.isEnabled()) if undo_before is not None else None
        press("publish", "Publish")
        ok = yield ("until", lambda: os.path.exists(v1), POLL_TIMEOUT_S)
        require(ok, "Publish writes grade_v001.ntpz", "status %r" % status_message())
        check(modal_class() is None, "Publish opens no dialog")
        check("grade_v001.ntpz" in status_message(), "the status bar names the published file (%r)" % status_message())
        undo_after = edit_menu_action("undo")
        undo_after = (undo_after.text(), undo_after.isEnabled()) if undo_after is not None else None
        check(undo_after == undo_before, "Publish is not an undo step (%r, was %r)" % (undo_after, undo_before))
        save_and_reset(os.path.join(gt.OUT, "m646_supervisor.ntpz"), "the supervisor's script")
        yield ("sleep", SETTLE_MS)

        gt.section("import into the artist's project")
        yield from through_file_dialog("actionImportTemplate", v1, "File > Import Template...")
        require(app.getNode("Blur1") is not None and app.getNode("Blur2") is not None, "the import created Blur1 and Blur2")
        tpl = template_node()
        require(tpl is not None, "the import created the Template node")
        check(tpl.getParam("templateName").getValue() == "grade", "the Template node is grade (%r)" % tpl.getParam("templateName").getValue())
        check(tpl.getParam("version").getValue() == 1, "the import is at version 1 (%r)" % tpl.getParam("version").getValue())
        check(tpl.getParam("publishDir").getValue() == publish_dir, "the publish folder is the one the file is in (%r)" % tpl.getParam("publishDir").getValue())
        tpl_name = tpl.getScriptName()
        members = sorted(["Blur1", "Blur2", tpl_name])
        got = yield from hull_selection("the artist's hull")
        check(got == members, "clicking the hull selects the members and the Template node (%r)" % got)
        got = yield from deep_click_selection("deep inside the artist's hull")
        check(tpl_name not in got and got != members, "a click deep inside the hull does not select the template (%r)" % got)
        app.getNode("Blur2").getParam(SIZE).set(ARTIST_SIZE, ARTIST_SIZE)
        blur(LOCAL, 0, 400)
        save_and_reset(artist, "the artist's project")
        yield ("sleep", SETTLE_MS)

        gt.section("publish version 2 from a fresh import")
        yield from through_file_dialog("actionImportTemplate", v1, "File > Import Template... (third project)")
        app.getNode("Blur1").getParam(SIZE).set(V2_SIZE, V2_SIZE)
        blur("Blur3", 0, 400, app.getNode("Blur2"))
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode("Blur3"), template_node()])
        yield from graph_menu("Blur3", "actionGraphAddToTemplate", "Add to Template (third project)", select=False)
        press("publish", "Publish version 2")
        ok = yield ("until", lambda: os.path.exists(v2), POLL_TIMEOUT_S)
        require(ok, "Publish from the fresh import writes grade_v002.ntpz", "status %r" % status_message())
        save_and_reset(os.path.join(gt.OUT, "m646_v2_source.ntpz"), "the version 2 script")
        yield ("sleep", SETTLE_MS)

        other = blur("Other1", 0, 0)
        other_tpl = app.defineTemplate([other], "other")
        require(other_tpl is not None, "app.defineTemplate() makes the other template")
        other_tpl.getParam("publishDir").setValue(other_dir)
        path = app.publishTemplate(other_tpl.getParam("templateKey").getValue())
        check(path == other_v1, "app.publishTemplate() returns the written path (%r)" % path)
        save_and_reset(os.path.join(gt.OUT, "m646_other.ntpz"), "the other template's script")
        yield ("sleep", SETTLE_MS)

        gt.section("update to latest")
        require(app.loadProject(artist) is not None, "reopen the artist's project")
        ok = yield ("until", lambda: template_node() is not None and template_node().getParam("newerVersion").getValue() == v2,
                    POLL_TIMEOUT_S)
        check(ok, "the reopened Template node shows version 2 as newer (%r)"
              % (template_node().getParam("newerVersion").getValue() if template_node() is not None else None))
        target = template_node().getParam("targetVersion")
        require(target is not None, "the Template node has a Target Version")
        options = [target.getOption(i) for i in range(target.getNumOptions())]
        check(options == ["2", "1"], "Target Version offers both published versions, newest first (%r)" % options)
        check(target.getValue() == 0, "Target Version starts on the latest version (%r)" % target.getValue())
        target = None
        for name in ("refresh", "updateToTarget", "addSelected", "removeSelected",
                     "templateInfo", "publishing", "templateUpdate", "members"):
            check(template_node().getParam(name) is not None, "the Template node has " + name)
        check(template_node().getParam("compareWithTarget") is None, "Compare With Target is gone")
        yield from open_template_panel()
        gt.shot("m646_template_knobs.png")
        gt.close_all_panels()
        before = snapshot()
        press("updateToLatest", "Update to Latest")
        ok = yield ("until", lambda: app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        require(ok, "Update to Latest previews the update", "status %r" % status_message())
        yield ("sleep", SETTLE_MS)
        check(modal_class() is None, "the preview opens no dialog")
        check(app.mergeBarMode() == "comparison", "the preview is the node graph's comparison (%r)" % app.mergeBarMode())
        check("Apply Update" in status_message(), "the status bar says to apply the update (%r)" % status_message())
        check(snapshot() == before, "the preview changes nothing")
        check(app.getDiffGhostCount() == 1, "the preview draws Blur3, which the update adds, as a ghost (%d)" % app.getDiffGhostCount())
        check(app.getDiffTint(app.getNode("Blur1")) == "changed", "the preview marks Blur1 as changed (%r)" % app.getDiffTint(app.getNode("Blur1")))
        check(app.getDiffTint(app.getNode("Blur2")) == "local",
              "the preview marks Blur2, whose size edit the update keeps, as local (%r)" % app.getDiffTint(app.getNode("Blur2")))
        counts = merge_bar_counts()
        check(counts is not None and "1 kept" in counts,
              "the merge bar counts the one local edit the update keeps (%r)" % counts)
        local_before = app.getNode(LOCAL).getPosition()
        check(app.getDiffTint(app.getNode(LOCAL)) == "",
              "the preview leaves Local, which the update moves out of Blur3's way, unmarked (%r)" % app.getDiffTint(app.getNode(LOCAL)))
        ghost = app.getDiffGhostRect(0)
        ghost_at = (ghost.x1, ghost.y1)
        gt.shot("m646_update_preview_adds.png")
        stepped = []
        for _ in range(3):
            win = main_window()
            shown = [b for b in win.findChildren(QPushButton, "mergeBarNextChange") if b.isVisible()] if win is not None else []
            if not check(len(shown) == 1, "the merge bar shows Next Change"):
                break
            shown[0].click()
            shown = None
            QApplication.processEvents()
            yield ("sleep", SETTLE_MS)
            rows = list(app.getMergePopoverRows())
            stepped.append(rows[0] if rows else None)
        gt.report("NOTE Next Change opened %r" % stepped)
        check(sorted(n for n in stepped if n) == ["Blur1", "Blur2", "Blur3"],
              "Next Change steps through Blur1's change, Blur2's kept edit and Blur3's ghost, opening each popover (%r)" % stepped)
        for popover in [w for w in QApplication.allWidgets() if w.objectName() == "MergePopover" and w.isVisible()]:
            send_key(popover, Qt.Key_Escape)
        popover = None
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode("Blur1")])
        QApplication.processEvents()
        yield from rename_on_focus("the update preview, after Escape closes Next Change's popover", "Blur1")
        check(app.hasPendingTemplateUpdate(), "opening and closing the rename editor keeps the update pending")
        app.getNode("Blur2").getParam(SIZE).set(PREVIEW_PICK_SIZE, PREVIEW_PICK_SIZE)
        yield ("sleep", SETTLE_MS)
        check(app.hasPendingTemplateUpdate(), "editing the graph keeps the update pending")
        button = apply_update_button()
        require(button is not None, "the merge bar shows Apply Update")
        button.click()
        button = None
        ok = yield ("until", lambda: app.getNode("Blur3") is not None, POLL_TIMEOUT_S)
        require(ok, "Apply Update adds Blur3", "status %r" % status_message())
        yield ("sleep", SETTLE_MS)
        check(modal_class() is None, "Apply Update opens no modal dialog (%r)" % modal_class())
        check(not app.hasPendingTemplateUpdate(), "no update is pending once applied")
        blur3_at = app.getNode("Blur3").getPosition()
        check(abs(blur3_at[0] - ghost_at[0]) < 0.5 and abs(blur3_at[1] - ghost_at[1]) < 0.5,
              "Blur3 lands where the preview drew its ghost (%r, ghost %r)" % (blur3_at, ghost_at))
        local_after = app.getNode(LOCAL).getPosition()
        check(local_after[1] > local_before[1], "the update pushes Local down out of Blur3's way (%r, was %r)" % (local_after, local_before))
        pairs = overlapping_pairs()
        check(not pairs, "no two nodes overlap after the update (%r)" % pairs)
        gt.shot("m646_update_no_overlap.png")
        check(app.mergeBarMode() != "comparison", "the comparison is gone once the update is applied")
        check(apply_update_button() is None, "Apply Update is hidden once the update is applied")
        report = report_text()
        check(report is not None, "Apply Update shows its report")
        report = report or ""
        check(report == app.getTemplateUpdateReport(), "the report shown is app.getTemplateUpdateReport()")
        lines = report.splitlines()
        added = lines.index("Nodes added:") if "Nodes added:" in lines else -1
        check(added >= 0 and lines[added + 1].startswith("  Blur3 ("), "the report lists Blur3 as added (%r)" % report)
        check(any(line.startswith("  Blur1.size: ") for line in lines), "the report lists Blur1's size change (%r)" % report)
        check(any(line.startswith("  Blur2.size: ") for line in lines), "the report lists the size picked during the preview, measured from before the preview (%r)" % report)
        check("Connections changed:" in lines and "Knobs changed:" in lines, "the report has knob and connection sections (%r)" % report)
        check("Conflicts raised: 0" in report, "the report says no conflict was raised (%r)" % report)
        check(os.path.normpath(app.getTemplateUpdateReportPath()) == os.path.normpath(report_path),
              "the report is written next to the project (%r)" % app.getTemplateUpdateReportPath())
        written = open(report_path).read() if os.path.exists(report_path) else ""
        check("Blur3" in written and "Conflicts raised: 0" in written, "the report file holds the report (%r)" % written)
        check(report_button("templateUpdateReportOk") is not None, "the report has an OK button")
        button = report_button("templateUpdateReportUndo")
        require(button is not None and button.isEnabled(), "the report's Undo Update is enabled right after the update")
        button.click()
        button = None
        ok = yield ("until", lambda: app.getNode("Blur3") is None, POLL_TIMEOUT_S)
        check(ok, "Undo Update takes Blur3 out again (%r)" % status_message())
        yield ("sleep", SETTLE_MS)
        check(report_text() is None, "Undo Update closes the report")
        check(template_node().getParam("version").getValue() == 1, "Undo Update puts the import back at version 1 (%r)"
              % template_node().getParam("version").getValue())
        check(size_of(app.getNode("Blur1")) != (V2_SIZE, V2_SIZE), "Undo Update gives Blur1 its own size back")
        check(app.getNode(LOCAL).getPosition() == local_before, "Undo Update puts Local back where it was (%r)" % (app.getNode(LOCAL).getPosition(),))
        check(not os.path.exists(report_path), "Undo Update takes the update's entry out of the report file, its only one")
        check(template_node().getParam("newerVersion").getValue() == v2, "after Undo Update, version 2 is newer again (%r)"
              % template_node().getParam("newerVersion").getValue())

        gt.section("leave out an added node")
        press("updateToLatest", "Update to Latest to leave Blur3 out")
        ok = yield ("until", lambda: app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        require(ok, "Update to Latest previews the update", "status %r" % status_message())
        yield ("sleep", SETTLE_MS)
        counts = merge_bar_counts()
        check(counts is not None and "1 incoming" in counts, "the merge bar counts Blur3, which the update adds, as incoming (%r)" % counts)
        yield from open_ghost_popover(0, "Blur3", "Blur3's ghost")
        check(default_cell("node") == "theirs", "Blur3, which the update adds, comes in by default (%s)" % default_cell("node"))
        button = shown_widget(QPushButton, "mergePopoverUseOurs_node")
        require(button is not None and button.isEnabled(), "Blur3's ghost offers an enabled Use Ours")
        button.click()
        button = None
        QApplication.processEvents()
        ok = yield ("until", lambda: [bool(g["leftOut"]) for g in app.getComparisonGhosts()] == [True], POLL_TIMEOUT_S)
        check(ok, "Use Ours leaves Blur3 out, its ghost drawn faded (%r)" % app.getComparisonGhosts())
        ok = yield ("until", lambda: "0 incoming" in (merge_bar_counts() or []), POLL_TIMEOUT_S)
        check(ok, "the merge bar no longer counts Blur3, left out, as incoming (%r)" % merge_bar_counts())
        ok = yield ("until", lambda: default_cell("node") == "ours", POLL_TIMEOUT_S)
        check(ok, "the popover highlights Ours as Blur3's pick (%s)" % default_cell("node"))
        check(app.hasPendingTemplateUpdate(), "leaving Blur3 out keeps the update pending")
        gt.shot("m646_update_preview_left_out.png")
        close_popovers()
        yield ("sleep", SETTLE_MS)
        button = apply_update_button()
        require(button is not None, "the merge bar shows Apply Update")
        button.click()
        button = None
        ok = yield ("until", lambda: not app.hasPendingTemplateUpdate() and report_text() is not None, POLL_TIMEOUT_S)
        require(ok, "Apply Update applies the update with Blur3 left out", "status %r" % status_message())
        check(app.getNode("Blur3") is None, "Apply Update leaves Blur3 out")
        check(size_of(app.getNode("Blur1")) == (V2_SIZE, V2_SIZE), "the update still takes version 2's Blur1 size (%r)" % (size_of(app.getNode("Blur1")),))
        check(source_of(app.getNode("Blur2")) == "Blur1", "Blur2 is still fed by Blur1 (%r)" % source_of(app.getNode("Blur2")))
        check(template_node().getParam("version").getValue() == 2, "the import is at version 2 (%r)" % template_node().getParam("version").getValue())
        button = report_button("templateUpdateReportUndo")
        require(button is not None and button.isEnabled(), "the report's Undo Update is enabled")
        button.click()
        button = None
        ok = yield ("until", lambda: template_node().getParam("version").getValue() == 1 and report_text() is None, POLL_TIMEOUT_S)
        check(ok, "Undo Update puts the import back at version 1 (%r)" % status_message())
        check(size_of(app.getNode("Blur1")) != (V2_SIZE, V2_SIZE), "Undo Update gives Blur1 its own size back")
        check(app.getNode("Blur3") is None, "Undo Update adds no Blur3")

        gt.section("update to latest again")
        press("updateToLatest", "Update to Latest after Undo Update")
        ok = yield ("until", lambda: app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        require(ok, "Update to Latest previews the update again", "status %r" % status_message())
        button = apply_update_button()
        require(button is not None, "the merge bar shows Apply Update again")
        button.click()
        button = None
        ok = yield ("until", lambda: app.getNode("Blur3") is not None and report_text() is not None, POLL_TIMEOUT_S)
        require(ok, "applying the update again adds Blur3 and shows the report", "status %r" % status_message())
        written = open(report_path).read() if os.path.exists(report_path) else ""
        check(written.count("Conflicts raised:") == 1, "the report file holds only the update applied again (%r)" % written)
        button = report_button("templateUpdateReportOk")
        require(button is not None, "the report has an OK button")
        button.click()
        button = None
        QApplication.processEvents()
        check(report_text() is None, "OK closes the report")
        check(size_of(app.getNode("Blur1")) == (V2_SIZE, V2_SIZE), "the update takes version 2's Blur1 size (%r)" % (size_of(app.getNode("Blur1")),))
        check(size_of(app.getNode("Blur2")) == (PREVIEW_PICK_SIZE, PREVIEW_PICK_SIZE), "the update keeps the Blur2 size picked during the preview (%r)" % (size_of(app.getNode("Blur2")),))
        check(source_of(app.getNode("Blur3")) == "Blur2", "Blur3 is fed by Blur2 (%r)" % source_of(app.getNode("Blur3")))
        check(conflict_rows() == 0, "the clean update raises no conflict (%d)" % conflict_rows())
        check(not any(app.isMergeConflictBadgeShown(app.getNode(n)) for n in ("Blur1", "Blur2", "Blur3")), "no node carries a conflict badge")
        check(template_node().getParam("version").getValue() == 2, "the Template node is at version 2 (%r)" % template_node().getParam("version").getValue())
        check(template_node().getParam("newerVersion").getValue() == "", "no newer version is shown after the update")

        gt.section("target version")
        before = snapshot()
        template_node().getParam("targetVersion").set(1)
        press("updateToTarget", "Update To Target on version 1")
        ok = yield ("until", lambda: app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        check(ok, "Update To Target previews the update to version 1 (%r)" % status_message())
        yield ("sleep", SETTLE_MS)
        check(app.mergeBarMode() == "comparison", "the preview is the node graph's comparison (%r)" % app.mergeBarMode())
        check(apply_update_button() is not None, "the merge bar shows Apply Update for the target")
        if not check(app.getDiffTint(app.getNode("Blur3")) == "removed",
                     "the preview to version 1 tints Blur3, which it would remove, as removed (%r)" % app.getDiffTint(app.getNode("Blur3"))):
            yield from explain_preview(("Blur3", LOCAL, "Blur1"))
        check(app.getDiffGhostCount() == 0, "the preview to version 1 adds no node (%d)" % app.getDiffGhostCount())
        gt.shot("m646_update_preview_removes.png")
        counts = merge_bar_counts()
        check(counts is not None and "1 removed" in counts, "the merge bar counts Blur3, which the update removes, as removed (%r)" % counts)
        kept_before = kept_count()
        require(app.openMergePopover(app.getNode("Blur3")), "open Blur3's merge popover")
        ok = yield ("until", lambda: list(app.getMergePopoverRows())[:1] == ["Blur3"], POLL_TIMEOUT_S)
        require(ok, "Blur3's merge popover lists Blur3", "rows %r" % list(app.getMergePopoverRows()))
        button = shown_widget(QPushButton, "mergePopoverUseOurs_node")
        require(button is not None and button.isEnabled(), "Blur3's popover offers an enabled Use Ours")
        button.click()
        button = None
        QApplication.processEvents()
        ok = yield ("until", lambda: "0 removed" in (merge_bar_counts() or []), POLL_TIMEOUT_S)
        check(ok, "keeping Blur3 takes it out of the removed count (%r)" % merge_bar_counts())
        check(kept_before is not None and kept_count() == kept_before + 1,
              "the merge bar counts Blur3, kept, with what the update keeps (%r, was %r)" % (kept_count(), kept_before))
        close_popovers()
        yield ("sleep", SETTLE_MS)
        app.clearGraphComparison()
        yield ("sleep", SETTLE_MS)
        check(not app.hasPendingTemplateUpdate(), "clearing the comparison drops the pending update")
        check(snapshot() == before, "previewing version 1 changes nothing")
        check(template_node().getParam("version").getValue() == 2, "the import stays at version 2")
        template_node().getParam("targetVersion").set(0)

        gt.section("kept local deletion")
        kept_path = os.path.join(gt.OUT, "m646_before_deletion.ntpz")
        require(app.saveProjectAs(kept_path), "save before deleting Blur2 and Blur3")
        before = snapshot()
        for name in ("Blur3", "Blur2"):
            app.getNode(name).destroy(False)
        yield ("sleep", SETTLE_MS)
        template_node().getParam("targetVersion").set(1)
        press("updateToTarget", "Update To Target on version 1 without Blur2 and Blur3")
        ok = yield ("until", lambda: app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        check(ok, "Update To Target previews the update to version 1 (%r)" % status_message())
        yield ("sleep", SETTLE_MS)
        ghosts = [(str(g["name"]), bool(g["kept"])) for g in app.getComparisonGhosts()]
        if not check(ghosts == [("Blur2", True)],
                     "the preview draws Blur2, deleted here and kept deleted by the update, as a kept ghost (%r)" % ghosts):
            yield from explain_preview(("Blur1", LOCAL))
        gt.shot("m646_update_preview_kept_deletion.png")
        gt.report("NOTE counts with Blur2's deletion kept: %r" % merge_bar_counts())
        yield from open_ghost_popover(0, "Blur2", "Blur2's kept ghost")
        check(default_cell("node") == "ours", "Blur2 stays deleted by default (%s)" % default_cell("node"))
        button = shown_widget(QPushButton, "mergePopoverUseTheirs_node")
        require(button is not None and button.isEnabled(), "Blur2's kept ghost offers an enabled Use Theirs")
        button.click()
        button = None
        QApplication.processEvents()
        ok = yield ("until", lambda: app.getNode("Blur2") is not None, POLL_TIMEOUT_S)
        check(ok, "Use Theirs on the kept ghost brings Blur2 back")
        check(app.hasPendingTemplateUpdate(), "bringing Blur2 back keeps the update pending")
        ok = yield ("until", lambda: app.getDiffGhostCount() == 0, POLL_TIMEOUT_S)
        check(ok, "the restored Blur2 is no longer drawn as a ghost (%d)" % app.getDiffGhostCount())
        gt.report("NOTE counts with Blur2 brought back: %r" % merge_bar_counts())
        close_popovers()
        yield ("sleep", SETTLE_MS)
        button = apply_update_button()
        require(button is not None, "the merge bar shows Apply Update for the target")
        button.click()
        button = None
        ok = yield ("until", lambda: not app.hasPendingTemplateUpdate(), POLL_TIMEOUT_S)
        require(ok, "Apply Update applies the update to version 1", "status %r" % status_message())
        yield ("sleep", SETTLE_MS)
        check(app.getNode("Blur2") is not None and source_of(app.getNode("Blur2")) == "Blur1",
              "after the update Blur2 is back, fed by Blur1 (%r)" % (source_of(app.getNode("Blur2")) if app.getNode("Blur2") is not None else None))
        check(app.getNode("Blur3") is None, "version 1 brings no Blur3 back")
        button = report_button("templateUpdateReportOk")
        if button is not None:
            button.click()
        button = None
        QApplication.processEvents()
        require(app.saveProjectAs(os.path.join(gt.OUT, "m646_after_deletion.ntpz")), "save the updated project")
        require(app.resetProject(), "reset the project")
        require(app.loadProject(kept_path) is not None, "reopen the project from before the deletion")
        ok = yield ("until", lambda: template_node() is not None and snapshot() == before, POLL_TIMEOUT_S)
        check(ok, "the reopened project holds Blur2 and Blur3 again")

        gt.section("refresh")
        ok = yield ("until", lambda: target_options() == ["2", "1"], POLL_TIMEOUT_S)
        check(ok, "the reopened project's Template node lists both versions (%r)" % target_options())
        template_node().getParam("publishDir").setValue(other_dir)
        yield ("sleep", 3 * SETTLE_MS)
        check(target_options() == ["2", "1"], "changing the publish folder does not rescan the versions (%r)" % target_options())
        press("refresh", "Refresh on the other folder")
        ok = yield ("until", lambda: target_options() != ["2", "1"], POLL_TIMEOUT_S)
        check(ok, "Refresh lists what the other folder holds, no version of this template (%r)" % target_options())
        template_node().getParam("publishDir").setValue(publish_dir)
        press("refresh", "Refresh on the publish folder")
        ok = yield ("until", lambda: target_options() == ["2", "1"], POLL_TIMEOUT_S)
        check(ok, "Refresh on the publish folder lists both versions again (%r)" % target_options())

        gt.section("up to date")
        before = snapshot()
        press("updateToLatest", "Update to Latest again")
        ok = yield ("until", lambda: "up to date" in status_message(), POLL_TIMEOUT_S)
        check(ok, "a second Update to Latest says the template is up to date (%r)" % status_message())
        check(modal_class() is None, "the up-to-date message is not a dialog")
        check(snapshot() == before, "the second update changes nothing")

        gt.section("update from another template")
        before = snapshot()
        flag, menu = yield from open_graph_menu("Blur1", "Update from File...", True)
        pick(menu, "actionGraphUpdateFromFile", "Update from File...")
        ok = yield ("until", lambda: modal_class() == "SequenceFileDialog", DIALOG_TIMEOUT_S)
        require(ok, "Update from File... opens a file dialog", "modal is %r" % modal_class())
        require(submit_open_dialog(other_v1), "Update from File...: chose " + os.path.basename(other_v1))
        ok = yield ("until", lambda: QApplication.activeModalWidget() is not None
                    and QApplication.activeModalWidget().objectName() == "templateMismatchDialog", DIALOG_TIMEOUT_S)
        require(ok, "another template's file raises the mismatch warning", "modal is %r" % modal_class())
        box = QApplication.activeModalWidget()
        check(box.findChild(QAbstractButton, "mergeAnywayButton") is not None, "the warning offers Merge Anyway")
        cancel = box.button(QMessageBox.Cancel) if isinstance(box, QMessageBox) else None
        if cancel is None:
            cancel = [b for b in box.findChildren(QAbstractButton) if b.text().replace("&", "") == "Cancel"][0]
        cancel.click()
        yield from wait_returned(flag, "Update from File... with another template")
        check(snapshot() == before, "Cancel leaves the graph unchanged")
        check(template_node().getParam("version").getValue() == 2, "Cancel leaves the import at version 2")

        gt.section("membership")
        got = yield from hull_selection("the updated hull")
        check(got == sorted(members + ["Blur3"]), "the hull holds Blur3 after the update (%r)" % got)
        yield from graph_menu("Blur3", "actionGraphRemoveFromTemplate", "Remove from Template")
        got = yield from hull_selection("the hull after Remove from Template")
        check(got == members, "Remove from Template takes Blur3 out of the hull (%r)" % got)
        check(app.getNode("Blur3") is not None, "the removed Blur3 stays in the project")
        app.setSelection([app.getNode("Blur3"), template_node()])
        yield from graph_menu("Blur3", "actionGraphAddToTemplate", "Add to Template", select=False)
        got = yield from hull_selection("the hull after Add to Template")
        check(got == sorted(members + ["Blur3"]), "Add to Template puts Blur3 back in the hull (%r)" % got)
        mid = blur("Mid", 0, 100, app.getNode("Blur1"))
        app.getNode("Blur2").disconnectInput(0)
        require(app.getNode("Blur2").connectInput(0, mid), "connect Mid to Blur2")
        yield ("sleep", SETTLE_MS)
        got = yield from hull_selection("the hull with Mid between members")
        check(got == sorted(members + ["Blur3", "Mid"]), "the hull goes round Mid, which has no origin (%r)" % got)
        yield from graph_menu("Mid", "actionGraphRemoveFromTemplate", "Remove from Template on Mid")
        got = yield from hull_selection("the hull after removing Mid")
        check(got == sorted(members + ["Blur3"]), "Remove from Template takes Mid, and only Mid, out (%r)" % got)

        gt.section("a new node joins the template")
        # The update pushed Local to just below Blur3, where a node made from Blur3 lands; a
        # right-click there would pick Local up too.
        local_x, local_y = app.getNode(LOCAL).getPosition()
        app.getNode(LOCAL).setPosition(local_x - 600, local_y)
        app.setSelection([app.getNode("Blur3")])
        QApplication.processEvents()
        made = app.createNodeInGraph(BLUR)
        require(made is not None, "createNodeInGraph() makes a Blur below Blur3")
        joined = made.getScriptName()
        made = None
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode(joined)])
        has_add, has_remove = yield from membership_menu(joined, "the new node's menu")
        check(has_remove and not has_add, "a node made with a member selected joins the template (add %r, remove %r)" % (has_add, has_remove))
        app.setSelection([app.getNode(joined)])
        press("removeSelected", "Remove Selected")
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode(joined)])
        has_add, has_remove = yield from membership_menu(joined, "the menu after Remove Selected")
        check(has_add and not has_remove, "Remove Selected takes the new node out (add %r, remove %r)" % (has_add, has_remove))
        app.setSelection([app.getNode(joined)])
        press("addSelected", "Add Selected")
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode(joined)])
        has_add, has_remove = yield from membership_menu(joined, "the menu after Add Selected")
        check(has_remove and not has_add, "Add Selected puts the new node back (add %r, remove %r)" % (has_add, has_remove))
        app.getNode(joined).destroy()
        yield ("sleep", SETTLE_MS)
        require(app.getNode(joined) is None, "delete the new node")

        gt.section("a node placed in the hull joins the template")
        b2x, b2y, b2w, b2h = rect_of(app.getNode("Blur2"))
        b3y = app.getNode("Blur3").getPosition()[1]
        inside = (b2x, (b2y + b2h + b3y) / 2.0 - b2h / 2.0)
        outside = (min(n.getPosition()[0] for n in app.getChildren()) - 400.0, b2y)
        placed = {}
        for where, pos in (("inside", inside), ("outside", outside)):
            app.clearSelection()
            QApplication.processEvents()
            props = {"CreateNodeArgsPropNodeInitialPosition": NatronEngine.FloatNodeCreationProperty([pos[0], pos[1]])}
            made = app.createNodeInGraph(BLUR, -1, None, props)
            require(made is not None, "createNodeInGraph() makes a Blur %s the hull" % where)
            placed[where] = made.getScriptName()
            made = None
        yield ("sleep", SETTLE_MS)
        app.setSelection([app.getNode(placed["inside"])])
        has_add, has_remove = yield from membership_menu(placed["inside"], "the menu of the node placed in the hull")
        check(has_remove and not has_add, "a node placed in the hull with nothing selected joins the template (add %r, remove %r)" % (has_add, has_remove))
        app.setSelection([app.getNode(placed["outside"])])
        has_add, has_remove = yield from membership_menu(placed["outside"], "the menu of the node placed outside the hull")
        check(not has_remove, "a node placed outside the hull does not join the template (add %r, remove %r)" % (has_add, has_remove))
        for name in placed.values():
            app.getNode(name).destroy()
        yield ("sleep", SETTLE_MS)
        require(all(app.getNode(n) is None for n in placed.values()), "delete the placed nodes")

        gt.section("delete the template node")
        view = graph_view()
        require(view is not None, "the node graph is up to delete in")
        app.setSelection([template_node()])
        QApplication.processEvents()
        send_key(view, Qt.Key_Backspace)
        ok = yield ("until", lambda: not template_nodes(), POLL_TIMEOUT_S)
        require(ok, "Backspace deletes the Template node")
        check(all(app.getNode(n) is not None for n in ("Blur1", "Blur2", "Blur3")), "the members stay")
        got = yield from hull_selection("the detached graph")
        check(got == [], "no hull is left to click (%r)" % got)
        names = yield from menu_names("Blur1", "the detached Blur1's menu")
        check(not any(a in names for a in TEMPLATE_ACTIONS), "the detached Blur1 has no origin: no template action (%r)" % names)
        if undo("the delete"):
            ok = yield ("until", lambda: template_node() is not None, POLL_TIMEOUT_S)
            check(ok, "one undo brings the Template node back")
            yield ("sleep", SETTLE_MS)
            names = yield from menu_names("Blur1", "the restored Blur1's menu")
            check("actionGraphUpdateToLatest" in names, "one undo restores Blur1's origin (%r)" % names)
            got = yield from hull_selection("the restored hull")
            check(got == sorted(members + ["Blur3"]), "one undo restores the hull (%r)" % got)
            check(template_node().getParam("version").getValue() == 2, "one undo restores the import's version")

        gt.section("copy and paste the template")
        original = template_node()
        require(original is not None, "one Template node to copy")
        original_key = original.getParam("templateKey").getValue()
        view = graph_view()
        require(view is not None, "the node graph is up to copy in")
        app.setSelection([original, app.getNode("Blur1"), app.getNode("Blur2")])
        QApplication.processEvents()
        send_key(view, Qt.Key_C, Qt.ControlModifier)
        send_key(view, Qt.Key_V, Qt.ControlModifier)
        ok = yield ("until", lambda: len(template_nodes()) == 2, POLL_TIMEOUT_S)
        require(ok, "pasting the copied Template node adds a second one")
        keys = sorted(n.getParam("templateKey").getValue() for n in template_nodes())
        check(len(set(keys)) == 2 and original_key in keys, "the pasted Template node has a key of its own (%r)" % keys)
        check(original.getParam("version").getValue() == 2, "the original template stays at version 2")
        original = None
        app.setSelection([app.getNode("Mid")])
        flag, menu = yield from open_graph_menu("Mid", "Mid's menu with two templates", False)
        submenu = menu.findChild(QMenu, "menuGraphAddToTemplate")
        entries = sorted(a.objectName() for a in submenu.actions()) if submenu is not None else []
        submenu = None
        menu.close()
        menu = None
        yield from wait_returned(flag, "Mid's menu with two templates")
        check(entries == sorted("actionGraphAddToTemplate:" + k for k in keys),
              "with two templates, Add to Template is a submenu naming each (%r)" % entries)
        if undo("the paste"):
            ok = yield ("until", lambda: len(template_nodes()) == 1, POLL_TIMEOUT_S)
            check(ok, "one undo removes the pasted Template node")
            yield ("sleep", SETTLE_MS)
            got = yield from hull_selection("the hull after undoing the paste")
            check(got == sorted(members + ["Blur3"]), "undoing the paste leaves the original hull (%r)" % got)
        gt.shot("m646_template_versions.png")

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
