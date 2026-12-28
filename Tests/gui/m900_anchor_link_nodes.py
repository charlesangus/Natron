"""A GUI test of Anchor, Link and Local Link nodes: creating an anchor from a Read in a Backdrop, the
hidden link edge, renames and recolours reaching the link, refused duplicate names, deleting and
restoring an anchor, re-adoption by name and its undo, a Local Link on a Grade, and a viewer on a link.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m900-anchors/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m900_anchor_link_nodes.py <AppImage or build/fast/App/Natron>'

Shots: m900_1_anchor_created.png, m900_2_edge_hidden.png, m900_2_edge_shown.png,
m900_3_renamed.png, m900_4_duplicate_refused.png, m900_5_anchor_deleted.png,
m900_5_anchor_restored.png, m900_6_readopted.png, m900_6_rename_adoption_undone.png, m900_7_local_link.png,
m900_8_viewer.png.
"""
import os
import re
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

BACKDROP_NAME = "Hero"
PLATE_STEM = "plate"
PLATE_COLOUR = (180, 70, 30)
RENAMED = "Plate_Renamed"
SPARE = "Spare"
RECOLOUR = (30, 200, 90)
COLOUR_SLACK = 0.02
PIXEL_SLACK = 8

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, Qt
    from PySide6.QtGui import QColor, QImage, QKeyEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QApplication, QColorDialog, QDialog, QDialogButtonBox, QGraphicsTextItem, QLabel,
                                   QLineEdit, QMainWindow, QPushButton)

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

    def send_key(widget, key, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, modifiers))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, modifiers))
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

    def edge_visible(node):
        """Whether the input edge of node is drawn, or None when the graph has no such edge."""
        full = node.getScriptName()
        for item in root_graph().scene().items():
            if item.data(2) == "classicEdge" and item.data(5) == full and int(item.data(4)) == 0:
                return item.isVisible()
        return None

    def link_pen(node):
        """The pen of node's revealed input edge as "dashed #rrggbb", "" when it is not revealed."""
        full = node.getScriptName()
        for item in root_graph().scene().items():
            if item.data(2) == "classicEdge" and item.data(5) == full and int(item.data(4)) == 0:
                return item.data(6) or ""
        return None

    def hex_colour(rgb):
        return QColor.fromRgbF(*rgb[0:3]).name()

    def label_item_rect(node):
        """The scene rect of the item showing node's tile text, or None when no item shows it."""
        # An Anchor's label holds only a font tag, so its tile shows the script name.
        label = re.sub(r"<[^>]*>", "", value(node, "label") or "").strip() or node.getLabel()
        for item in root_graph().scene().items():
            if isinstance(item, QGraphicsTextItem) and item.isVisible() and label and label in item.toPlainText():
                return item.sceneBoundingRect()
        return None

    def glyph_rects():
        return [item.sceneBoundingRect() for item in root_graph().scene().items()
                if item.data(0) == "nodeTileGlyph" and item.isVisible()]

    def check_label_fits(node, what):
        rect = label_item_rect(node)
        widths = (rect.width(), node.getSize()[0]) if rect is not None else None
        check(widths is not None and widths[0] <= widths[1] + 1,
              "%s's label fits its tile (label, tile widths %r)" % (what, widths))
        if rect is not None:
            inner = rect.adjusted(1, 1, -1, -1)
            check(not any(inner.intersects(g) for g in glyph_rects()),
                  "%s's label clears the tile glyphs (label %r)" % (what, rect))

    def close_to(a, b):
        return a is not None and b is not None and all(abs(x - y) <= COLOUR_SLACK for x, y in zip(a, b))

    def qcolour(rgb):
        return tuple(c / 255.0 for c in rgb)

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

    def dialog_error(title):
        d = find_dialog(title)
        if d is None:
            return None
        for label in d.findChildren(QLabel):
            if "e05050" in label.styleSheet() and label.isVisible():
                return label.text()
        return ""

    def dialog_pick_colour(title, rgb):
        d = find_dialog(title)
        buttons = [b for b in d.findChildren(QPushButton) if not b.text() and b.isVisible()]
        require(len(buttons) == 1, "the dialog has one colour button (found %d)" % len(buttons))
        buttons[0].click()
        picker = None

        def picker_up():
            return any(isinstance(w, QColorDialog) and w.isVisible() for w in QApplication.topLevelWidgets())

        ok = yield ("until", picker_up, 5.0)
        require(ok, "the colour picker opens")
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QColorDialog) and w.isVisible():
                picker = w
        picker.setCurrentColor(QColor(*rgb))
        picker.accept()
        picker = None
        yield ("sleep", 200)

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

    def delete_selected():
        yield from activate()
        send_key(root_graph(), Qt.Key_Backspace)

    # ---- scene ---------------------------------------------------------------------------------

    def make_plate():
        folder = os.path.join(gt.OUT, "m900-plate")
        if not os.path.isdir(folder):
            os.makedirs(folder)
        path = os.path.join(folder, "%s_v001.png" % PLATE_STEM)
        image = QImage(512, 512, QImage.Format_RGB32)
        image.fill(QColor(*PLATE_COLOUR))
        require(image.save(path), "wrote the plate image")
        return path

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("setup")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        backdrop = app.createNode("Backdrop", -1, None, props)
        require(backdrop is not None, "create a Backdrop", gt.plugin_problem("Backdrop"))
        backdrop.setScriptName(BACKDROP_NAME)
        backdrop.setPosition(-120, -80)
        backdrop.setSize(520, 420)
        read = app.createReader(make_plate(), None, props)
        require(read is not None, "create a Read of the plate")
        read.setPosition(0, 0)
        read_name = read.getScriptName()
        grade = app.createNode("Grade", -1, None, props)
        require(grade is not None, "create a Grade", gt.plugin_problem("Grade"))
        grade.setPosition(700, 0)
        require(grade.connectInput(0, read), "the Read feeds the Grade")
        constant = app.createNode("Constant", -1, None, props)
        require(constant is not None, "create a Constant", gt.plugin_problem("Constant"))
        constant.setPosition(700, 400)
        constant_name = constant.getScriptName()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("1 create anchor")
        expected = "%s_%s" % (backdrop.getScriptName(), PLATE_STEM)
        yield from create_anchor_on(app.getNode(read_name), shortcut=(Qt.Key_A, Qt.NoModifier))
        anchors = children(ANCHOR_ID)
        check(len(anchors) == 1, "one anchor was created (found %d)" % len(anchors))
        anchor_name = anchors[0].getScriptName() if anchors else ""
        check(anchor_name == expected, "the anchor is named after the Backdrop and the file stem: %r (got %r)" % (expected, anchor_name))
        anchor = app.getNode(anchor_name)
        check(anchor.getInput(0) is not None and anchor.getInput(0).getScriptName() == read_name, "the anchor is fed by the Read")
        anchor_id = value(anchor, "anchorId")
        check(bool(anchor_id), "the anchor has an anchorId (%r)" % (anchor_id,))
        links = children(LINK_ID)
        check(len(links) == 1, "one link was created with the anchor (found %d)" % len(links))
        link_name = links[0].getScriptName()
        link = app.getNode(link_name)
        check(link.getInput(0) is not None and link.getInput(0).getScriptName() == anchor_name, "the link is fed by the anchor")
        check(value(link, "anchorId") == anchor_id, "the link carries the anchor's id")
        check(value(link, "anchorName") == anchor_name, "the link carries the anchor's name")
        check(value(link, "label") == "→ " + anchor_name, "the link's tile reads '-> %s' (got %r)" % (anchor_name, value(link, "label")))
        check(close_to(link.getColor(), anchor.getColor()), "the link has the anchor's colour")
        frame_graph()
        yield ("sleep", SETTLE_MS)
        check_label_fits(link, "the link")
        check_label_fits(anchor, "the anchor")
        gt.shot("m900_1_anchor_created.png")

        gt.section("2 link edge")
        select()
        ok = yield ("until", lambda: edge_visible(app.getNode(link_name)) is False, 5.0)
        check(ok, "the link's input edge is hidden with nothing selected (got %r)" % edge_visible(app.getNode(link_name)))
        gt.shot("m900_2_edge_hidden.png")
        select(app.getNode(anchor_name))
        ok = yield ("until", lambda: edge_visible(app.getNode(link_name)) is True, 5.0)
        check(ok, "the link's input edge is shown when the anchor is selected (got %r)" % edge_visible(app.getNode(link_name)))
        expected_pen = "dashed " + hex_colour(app.getNode(anchor_name).getColor())
        check(link_pen(app.getNode(link_name)) == expected_pen,
              "the revealed link edge is drawn %r (got %r)" % (expected_pen, link_pen(app.getNode(link_name))))
        gt.shot("m900_2_edge_shown.png")
        select(app.getNode(link_name))
        ok = yield ("until", lambda: edge_visible(app.getNode(link_name)) is True, 5.0)
        check(ok, "the link's input edge is shown when the link is selected")
        select()

        gt.section("3 rename and recolour")
        old_name = anchor_name
        select(app.getNode(anchor_name))
        yield from run_command("createAnchor", "Edit Anchor")
        check(dialog_name("Edit Anchor") == old_name, "the edit dialog starts with the anchor's name")
        dialog_set_name("Edit Anchor", RENAMED)
        yield from dialog_pick_colour("Edit Anchor", RECOLOUR)
        dialog_press("Edit Anchor", QDialogButtonBox.Ok)
        ok = yield ("until", lambda: app.getNode(RENAMED) is not None and app.getNode(old_name) is None, POLL_TIMEOUT_S)
        require(ok, "the anchor is renamed to %s" % RENAMED)
        anchor_name = RENAMED
        yield ("sleep", SETTLE_MS)
        anchor = app.getNode(anchor_name)
        link = app.getNode(link_name)
        check(close_to(anchor.getColor(), qcolour(RECOLOUR)), "the anchor has the new colour (got %r)" % (anchor.getColor(),))
        check(value(link, "anchorName") == RENAMED, "the link's anchorName follows the rename (got %r)" % (value(link, "anchorName"),))
        check(value(link, "label") == "→ " + RENAMED, "the link's tile follows the rename (got %r)" % (value(link, "label"),))
        check(close_to(link.getColor(), qcolour(RECOLOUR)), "the link follows the colour (got %r)" % (link.getColor(),))
        check(value(link, "anchorId") == anchor_id, "the anchorId is unchanged by the rename")
        frame_graph()
        gt.shot("m900_3_renamed.png")

        gt.section("4 duplicate name")
        second_suggestion = yield from create_anchor_on(app.getNode(constant_name))
        second_name = second_suggestion
        select(app.getNode(second_name))
        yield from run_command("createAnchor", "Edit Anchor")
        dialog_set_name("Edit Anchor", RENAMED)
        dialog_press("Edit Anchor", QDialogButtonBox.Ok)
        yield ("sleep", SETTLE_MS)
        error = dialog_error("Edit Anchor")
        check(find_dialog("Edit Anchor") is not None, "the dialog stays open on a duplicate name")
        check(bool(error), "the dialog shows an inline error (got %r)" % (error,))
        gt.shot("m900_4_duplicate_refused.png")
        dialog_press("Edit Anchor", QDialogButtonBox.Cancel)
        ok = yield ("until", lambda: find_dialog("Edit Anchor") is None, 5.0)
        check(ok, "the dialog closes on Cancel")
        check(app.getNode(second_name) is not None, "the second anchor keeps its name %s" % second_name)
        check(len(children(ANCHOR_ID)) == 2 and app.getNode(RENAMED).getPluginID() == ANCHOR_ID,
              "the first anchor is untouched")

        gt.section("5 delete and undo")
        select(app.getNode(anchor_name))
        yield from delete_selected()
        ok = yield ("until", lambda: app.getNode(anchor_name) is None, 10.0)
        require(ok, "Backspace deleted the anchor")
        yield ("sleep", SETTLE_MS)
        link = app.getNode(link_name)
        check(link.getInput(0) is None, "the deleted anchor's link is disconnected")
        message = link.getPersistentMessage() or ""
        check("no longer exists" in message and anchor_name in message, "the link warns about the missing anchor (got %r)" % message)
        check(value(link, "anchorName") == anchor_name and value(link, "anchorId") == anchor_id, "the link keeps its anchorName and anchorId")
        frame_graph()
        yield ("sleep", SETTLE_MS)
        check_label_fits(link, "the orphaned link")
        gt.shot("m900_5_anchor_deleted.png")
        undo()
        ok = yield ("until", lambda: app.getNode(anchor_name) is not None, 10.0)
        require(ok, "undo restored the anchor")
        yield ("sleep", SETTLE_MS)
        link = app.getNode(link_name)
        check(link.getInput(0) is not None and link.getInput(0).getScriptName() == anchor_name, "undo reconnected the link to the anchor")
        check(not (link.getPersistentMessage() or ""), "undo cleared the link's warning (got %r)" % (link.getPersistentMessage(),))
        check(value(app.getNode(anchor_name), "anchorId") == anchor_id, "the restored anchor keeps its anchorId")
        frame_graph()
        gt.shot("m900_5_anchor_restored.png")

        gt.section("6 re-adoption")
        select(app.getNode(anchor_name))
        yield from delete_selected()
        ok = yield ("until", lambda: app.getNode(anchor_name) is None, 10.0)
        require(ok, "the anchor was deleted again")
        yield ("sleep", SETTLE_MS)
        check(app.getNode(link_name).getInput(0) is None, "the link is orphaned again")
        yield from create_anchor_on(app.getNode(read_name), name=anchor_name)
        new_anchor = app.getNode(anchor_name)
        new_id = value(new_anchor, "anchorId")
        check(bool(new_id) and new_id != anchor_id, "the new anchor has a fresh anchorId")
        ok = yield ("until", lambda: app.getNode(link_name).getInput(0) is not None, 10.0)
        check(ok, "the orphaned link re-adopts the new anchor")
        link = app.getNode(link_name)
        check(link.getInput(0) is not None and link.getInput(0).getScriptName() == anchor_name, "the link is fed by the new anchor")
        check(value(link, "anchorId") == new_id, "the link took over the new anchorId (got %r)" % (value(link, "anchorId"),))
        check(not (link.getPersistentMessage() or ""), "the re-adopted link has no warning (got %r)" % (link.getPersistentMessage(),))
        check(close_to(link.getColor(), new_anchor.getColor()), "the re-adopted link has the new anchor's colour")
        frame_graph()
        gt.shot("m900_6_readopted.png")

        gt.section("6b undoing a rename that re-adopted")
        readopted_id = new_id
        readopted_colour = link.getColor()
        select(app.getNode(anchor_name))
        yield from delete_selected()
        ok = yield ("until", lambda: app.getNode(anchor_name) is None, 10.0)
        require(ok, "the anchor was deleted a third time")
        yield ("sleep", SETTLE_MS)
        yield from create_anchor_on(app.getNode(read_name), name=SPARE)
        check(app.getNode(link_name).getInput(0) is None, "an anchor of another name adopts nothing")
        select(app.getNode(SPARE))
        yield from run_command("createAnchor", "Edit Anchor")
        dialog_set_name("Edit Anchor", anchor_name)
        dialog_press("Edit Anchor", QDialogButtonBox.Ok)
        ok = yield ("until", lambda: app.getNode(anchor_name) is not None and app.getNode(link_name).getInput(0) is not None, POLL_TIMEOUT_S)
        require(ok, "renaming %s to %s re-adopts the orphaned link" % (SPARE, anchor_name))
        yield ("sleep", SETTLE_MS)
        undo()
        ok = yield ("until", lambda: app.getNode(SPARE) is not None and app.getNode(link_name).getInput(0) is None, 10.0)
        check(ok, "undoing the rename gives the anchor its old name and orphans the link again")
        yield ("sleep", SETTLE_MS)
        link = app.getNode(link_name)
        message = link.getPersistentMessage() or ""
        check("no longer exists" in message and anchor_name in message, "the link warns about its missing anchor again (got %r)" % message)
        check(value(link, "anchorName") == anchor_name, "the link's anchorName is back to %r (got %r)" % (anchor_name, value(link, "anchorName")))
        check(value(link, "anchorId") == readopted_id, "the link's anchorId is back (got %r)" % (value(link, "anchorId"),))
        check(value(link, "label") == "→ " + anchor_name, "the link's tile is back to '-> %s' (got %r)" % (anchor_name, value(link, "label")))
        check(close_to(link.getColor(), readopted_colour), "the link's colour is back (got %r)" % (link.getColor(),))
        frame_graph()
        gt.shot("m900_6_rename_adoption_undone.png")
        redo()
        ok = yield ("until", lambda: app.getNode(anchor_name) is not None and app.getNode(link_name).getInput(0) is not None, 10.0)
        check(ok, "redoing the rename re-adopts the link")
        yield ("sleep", SETTLE_MS)
        link = app.getNode(link_name)
        check(link.getInput(0) is not None and link.getInput(0).getScriptName() == anchor_name, "the link is fed by the renamed anchor")
        check(not (link.getPersistentMessage() or ""), "the re-adopted link has no warning (got %r)" % (link.getPersistentMessage(),))

        gt.section("7 local link")
        grade_name = grade.getScriptName()
        select(app.getNode(grade_name))
        yield from activate()
        QMetaObject.invokeMethod(root_graph(), "createLocalLink")
        ok = yield ("until", lambda: len(children(LOCAL_LINK_ID)) == 1, 5.0)
        require(ok, "Create Local Link made a Local Link")
        yield ("sleep", SETTLE_MS)
        local_name = children(LOCAL_LINK_ID)[0].getScriptName()
        local = app.getNode(local_name)
        check(local.getInput(0) is not None and local.getInput(0).getScriptName() == grade_name, "the local link is fed by the Grade")
        check(value(local, "label") == "Local: " + grade_name, "the local link reads 'Local: %s' (got %r)" % (grade_name, value(local, "label")))
        select()
        ok = yield ("until", lambda: edge_visible(app.getNode(local_name)) is False, 5.0)
        check(ok, "the local link's input edge is hidden with nothing selected (got %r)" % edge_visible(app.getNode(local_name)))
        select(app.getNode(grade_name))
        ok = yield ("until", lambda: edge_visible(app.getNode(local_name)) is True, 5.0)
        check(ok, "the local link's input edge is shown when its source is selected")
        select()
        require(app.getNode(grade_name).setScriptName("Graded"), "renamed the Grade")
        ok = yield ("until", lambda: value(app.getNode(local_name), "label") == "Local: Graded", 5.0)
        check(ok, "the local link's label follows the Grade's rename (got %r)" % (value(app.getNode(local_name), "label"),))
        frame_graph()
        gt.shot("m900_7_local_link.png")

        gt.section("8 viewer")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer", -1, None, props)
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 500)
        gt.close_all_panels()
        require(viewer.connectInput(0, app.getNode(read_name)), "the Viewer shows the Read")
        ok = yield ("until", lambda: gt.viewer_up(), POLL_TIMEOUT_S)
        require(ok, "the viewer is visible")

        def plate_on_screen():
            c = gt.viewer_centre_colour()
            return c is not None and max(c) - min(c) >= 40

        ok = yield ("until", plate_on_screen, POLL_TIMEOUT_S)
        require(ok, "the viewer shows the plate (got %r)" % (gt.viewer_centre_colour(),))
        yield ("sleep", SETTLE_MS)
        reference = gt.viewer_centre_colour()
        # connectInput refuses an input that is already connected.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, app.getNode(link_name)), "the Viewer shows the link")

        def same_as_reference():
            c = gt.viewer_centre_colour()
            return c is not None and all(abs(a - b) <= PIXEL_SLACK for a, b in zip(c, reference))

        ok = yield ("until", same_as_reference, POLL_TIMEOUT_S)
        check(ok, "the viewer on the link shows the plate: %r against the Read's %r" % (gt.viewer_centre_colour(), reference))
        frame_graph()
        gt.shot("m900_8_viewer.png")

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
