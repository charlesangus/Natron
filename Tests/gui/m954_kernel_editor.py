"""The kernel code editor a GeoWrangle's snippet knob shows in its panel, driven through the panel's own widgets.

Graph: GeoPrimitive -> GeoWrangle -> Viewer1.

Checks that typing never reaches the knob, that Ctrl+Enter commits one undoable edit, that the node
cooks the committed code (a broken snippet reports its error, the repaired one clears it), and that
undo and redo walk the snippet back and forward. The editor's height follows its line count between
a minimum and a cap, a height set through the resize handle overrides that, and the explicit height
survives saving and reopening the project. The error row keeps its height so the editor never moves
when an error appears, find next/previous (F3, Ctrl+G, Enter and their Shift forms) wraps around in
the inline editor and the pop-out, and the pop-out's editor fills its window.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
SCREEN_W = 1920
SCREEN_H = 1080
MIN_AUTO_LINES = 8
MAX_AUTO_LINES = 25
EXPLICIT_HEIGHT = 330
PROJECT_NAME = "m954_kernel_editor.ntpz"
DIALOG_POLL_MS = 100
DIAGNOSIS_TIMEOUT_S = 15.0

# Typing "{" auto-closes it, so the closing brace is never typed.
GOOD_LINES = ["if (@ptnum > 0) {", "@P.y += 1;", "@P.x += 1;"]
GOOD_LINES_INDENTED = ["if (@ptnum > 0) {", "    @P.y += 1;", "    @P.x += 1;", "}"]
BROKEN_LINES = ["@P += ;"]
HIGHLIGHT_LINES = [
    "/* tint by height,",
    "   across three lines */",
    "vector c = v@Cd;",
    "float h = fit(@P.y, 0, 10, 0.0, 1.5e0);",
    "if (@ptnum > 0) { @Cd = c * h + noise(@P); } // done",
    "s@name = \"point\";",
]

try:
    from guitest import (check, close_all_panels, finish, node_error, plugin_problem, require, run, shot, viewer_up,
                         widgets_of)
    from PySide6.QtCore import QMetaObject, QPoint, Qt, QTimer
    from PySide6.QtTest import QTest
    from PySide6.QtGui import QSyntaxHighlighter, QTextCharFormat, QTextCursor
    from PySide6.QtWidgets import (QApplication, QFrame, QLabel, QLineEdit, QMessageBox, QPlainTextEdit, QToolButton,
                                   QWidget)

    held = []

    def hold(w):
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    grid = app.createNode("GeoPrimitive")
    require(grid is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    wrangle = app.createNode("GeoWrangle")
    require(wrangle is not None, "create GeoWrangle", plugin_problem("GeoWrangle"))
    require(wrangle.getParam("snippet") is not None, "GeoWrangle has a snippet parameter")
    require(wrangle.connectInput(0, grid), "connect the GeoWrangle to the GeoPrimitive")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    grid.setPosition(0, 0)
    wrangle.setPosition(0, 100)
    viewer.setPosition(0, 220)

    def scene_view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def snippet_value():
        return wrangle.getParam("snippet").getValue()

    def node_graph_view():
        graphs = widgets_of("NodeGraph")
        visible = [g for g in graphs if g.isVisible()]
        return hold(visible[0] if visible else (graphs[0] if graphs else None))

    def panel_of_wrangle():
        label = wrangle.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return hold(panel)
            except RuntimeError:
                continue
        return None

    def editor_of(panel):
        found = [hold(e) for e in panel.findChildren(QPlainTextEdit)
                 if e.isVisible() and e.objectName() == "kernelCodeEdit"]
        return found[0] if len(found) == 1 else None

    def button_with_tip(panel, text):
        from PySide6.QtWidgets import QAbstractButton
        found = [hold(b) for b in panel.findChildren(QAbstractButton) if text in b.toolTip()]
        return found[0] if found else None

    def type_lines(editor, lines):
        editor.setFocus()
        QTest.keyClick(editor, Qt.Key_A, Qt.ControlModifier)
        QTest.keyClick(editor, Qt.Key_Delete)
        for i, line in enumerate(lines):
            if i:
                QTest.keyClick(editor, Qt.Key_Return)
            QTest.keyClicks(editor, line)
        QApplication.processEvents()

    def commit(editor):
        QTest.keyClick(editor, Qt.Key_Return, Qt.ControlModifier)
        QApplication.processEvents()

    def panel_fits(panel):
        origin = panel.mapToGlobal(QPoint(0, 0))
        return (origin.x() >= 0 and origin.y() >= 0 and origin.x() + panel.width() <= SCREEN_W
                and origin.y() + panel.height() <= SCREEN_H)

    def handle_of(panel):
        found = [hold(f) for f in panel.findChildren(QFrame) if f.isVisible() and f.objectName() == "kernelCodeResizeHandle"]
        return found[0] if len(found) == 1 else None

    def named_child(root, cls, name):
        found = [hold(w) for w in root.findChildren(cls) if w.objectName() == name]
        return found[0] if len(found) == 1 else None

    def match_line(ed):
        cursor = ed.textCursor()
        return cursor.blockNumber() if cursor.hasSelection() else -1

    def key(target, k, mods=Qt.NoModifier):
        QTest.keyClick(target, k, mods)
        QApplication.processEvents()

    def dismissing_dialogs(call):
        seen = []

        def answer():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox):
                seen.append(box.text())
                button = box.button(QMessageBox.StandardButton.Discard)
                if button is not None:
                    button.click()
                else:
                    box.done(0)

        timer = QTimer()
        timer.timeout.connect(answer)
        timer.start(DIALOG_POLL_MS)
        try:
            result = call()
        finally:
            timer.stop()
            timer = None
        return result, seen

    def open_wrangle_panel(graph):
        app.selectNode(wrangle, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def steps():
        global wrangle
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the GeoWrangle")
        # Geometry shows in the 3D view, which replaces the 2D viewer; its cook is what reports snippet errors.
        ok = yield ("until", lambda: scene_view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows the GeoWrangle's geometry in the 3D view")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        close_all_panels()
        app.selectNode(wrangle, True)
        window = graph.window()
        window.activateWindow()
        window.raise_()
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of_wrangle() is not None, POLL_TIMEOUT_S)
        require(ok, "open the GeoWrangle's settings panel")
        panel = panel_of_wrangle()
        yield ("sleep", SETTLE_MS)
        editor = editor_of(panel)
        require(editor is not None, "the panel has exactly one visible kernel code editor")
        check(panel_fits(panel), "the panel fits the %dx%d screen (at %r, %dx%d)"
              % (SCREEN_W, SCREEN_H, panel.mapToGlobal(QPoint(0, 0)).toTuple(), panel.width(), panel.height()))
        check(not editor.isReadOnly(), "the editor of an enabled knob is editable")
        original = snippet_value()
        check(editor.toPlainText() == original, "the editor shows the knob's value (%r)" % editor.toPlainText())
        check(editor.tabStopDistance() > 0, "the editor has a tab stop")

        good = "\n".join(GOOD_LINES_INDENTED)
        type_lines(editor, GOOD_LINES)
        yield ("sleep", SETTLE_MS)
        check(snippet_value() == original, "typing alone does not change the knob (%r)" % snippet_value())
        check(editor.toPlainText() == good,
              "Enter keeps the indent and indents after an opening brace (%r)" % editor.toPlainText())
        shot("m954-typed.png")

        commit(editor)
        ok = yield ("until", lambda: snippet_value() == good, POLL_TIMEOUT_S)
        check(ok, "Ctrl+Enter commits the editor's text to the knob (%r)" % snippet_value())
        ok = yield ("until", lambda: node_error(wrangle) == "", POLL_TIMEOUT_S)
        check(ok, "the node cooks the committed snippet without an error (%r)" % node_error(wrangle))
        yield ("sleep", SETTLE_MS)
        shot("m954-kernel-editor.png")

        status = [hold(l) for l in panel.findChildren(QLabel) if l.objectName() == "kernelCodeStatus"]
        require(len(status) == 1, "the panel has one kernel code status label")
        status = status[0]
        check(status.isVisible() and status.text() == "", "the error row is present and empty while the code is clean")
        status_height = status.height()
        check(0 < status_height <= 2 * status.fontMetrics().height(),
              "the error row is one line high (%d px)" % status_height)
        editor_geometry = (editor.y(), editor.height())
        type_lines(editor, BROKEN_LINES)
        ok = yield ("until", lambda: status.isVisible() and status.text() != "", DIAGNOSIS_TIMEOUT_S)
        check(ok and re.match(r"Line 1, column \d+: ", status.text()) is not None,
              "typing a broken snippet shows its line and column in the status label (%r)" % status.text())
        check(status.height() == status_height, "the error row keeps its height with an error (%d px, was %d)"
              % (status.height(), status_height))
        check((editor.y(), editor.height()) == editor_geometry,
              "the error does not move or resize the inline editor (%r, was %r)" % ((editor.y(), editor.height()), editor_geometry))
        check(any(sel.format.underlineStyle() == QTextCharFormat.UnderlineStyle.WaveUnderline for sel in editor.extraSelections()),
              "the error is underlined in the editor")
        yield ("sleep", SETTLE_MS)
        shot("m954-error-mark.png")
        type_lines(editor, GOOD_LINES)
        ok = yield ("until", lambda: status.text() == "" and status.isVisible(), DIAGNOSIS_TIMEOUT_S)
        check(ok, "fixing the snippet clears the status label and keeps the row (%r)" % status.text())
        check(status.height() == status_height, "the empty error row keeps its height (%d px)" % status.height())
        check(not any(sel.format.underlineStyle() == QTextCharFormat.UnderlineStyle.WaveUnderline for sel in editor.extraSelections()),
              "the underline is gone once the snippet is clean")
        type_lines(editor, BROKEN_LINES)
        commit(editor)
        broken = "\n".join(BROKEN_LINES)
        ok = yield ("until", lambda: snippet_value() == broken, POLL_TIMEOUT_S)
        check(ok, "the broken snippet is committed (%r)" % snippet_value())
        pattern = re.compile(r"line 1")
        ok = yield ("until", lambda: pattern.search(node_error(wrangle)) is not None, POLL_TIMEOUT_S)
        check(ok, "the node cooks the committed code and reports its error (%r)" % node_error(wrangle))

        undo = button_with_tip(panel, "Undo the last change")
        require(undo is not None and undo.isEnabled(), "the panel's undo button is enabled")
        undo.click()
        ok = yield ("until", lambda: snippet_value() == good, POLL_TIMEOUT_S)
        check(ok, "undo restores the previous snippet (%r)" % snippet_value())
        ok = yield ("until", lambda: editor.toPlainText() == good, POLL_TIMEOUT_S)
        check(ok, "the editor follows the undone value (%r)" % editor.toPlainText())
        ok = yield ("until", lambda: node_error(wrangle) == "", POLL_TIMEOUT_S)
        check(ok, "undo to the good snippet clears the node's error (%r)" % node_error(wrangle))
        undo = button_with_tip(panel, "Undo the last change")
        undo.click()
        ok = yield ("until", lambda: snippet_value() == original, POLL_TIMEOUT_S)
        check(ok, "a second undo restores the original snippet (%r)" % snippet_value())
        redo = button_with_tip(panel, "Redo the last change")
        require(redo is not None and redo.isEnabled(), "the panel's redo button is enabled")
        redo.click()
        ok = yield ("until", lambda: snippet_value() == good, POLL_TIMEOUT_S)
        check(ok, "redo returns to the committed snippet (%r)" % snippet_value())

        highlighters = editor.document().findChildren(QSyntaxHighlighter)
        check(len(highlighters) == 1, "the editor's document has one syntax highlighter (%d)" % len(highlighters))
        type_lines(editor, HIGHLIGHT_LINES)
        yield ("sleep", SETTLE_MS)
        check(snippet_value() == good, "uncommitted highlighting text does not reach the knob (%r)" % snippet_value())
        shot("m954-highlighting.png")

        find_bar = named_child(panel, QWidget, "kernelFindBar")
        find_field = named_child(panel, QLineEdit, "kernelFindField")
        require(find_bar is not None and find_field is not None, "the panel has one find bar with a find field")
        check(named_child(find_bar, QToolButton, "kernelFindPrevious") is not None
              and named_child(find_bar, QToolButton, "kernelFindNext") is not None,
              "the find bar has previous and next buttons")
        editor.setPlainText("foo = 1;\nbar = foo;\nfoo += bar;")
        yield ("sleep", SETTLE_MS)
        editor.setFocus()
        cursor = editor.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.Start)
        editor.setTextCursor(cursor)
        check(not find_bar.isVisible(), "the find bar starts hidden")
        key(editor, Qt.Key_F3)
        check(find_bar.isVisible(), "F3 with no search opens the find bar")
        QTest.keyClicks(find_field, "foo")
        key(find_field, Qt.Key_Return)
        check(match_line(editor) == 0, "Enter in the find field selects the first match (line %d)" % match_line(editor))
        key(find_field, Qt.Key_F3)
        check(match_line(editor) == 1, "F3 in the find field selects the next match (line %d)" % match_line(editor))
        key(find_field, Qt.Key_F3, Qt.ShiftModifier)
        check(match_line(editor) == 0, "Shift+F3 in the find field selects the previous match (line %d)" % match_line(editor))
        key(find_field, Qt.Key_Return, Qt.ShiftModifier)
        check(match_line(editor) == 2, "Shift+Enter wraps from the first match to the last (line %d)" % match_line(editor))
        editor.setFocus()
        key(editor, Qt.Key_G, Qt.ControlModifier)
        check(match_line(editor) == 0, "Ctrl+G in the editor wraps from the last match to the first (line %d)" % match_line(editor))
        key(editor, Qt.Key_G, Qt.ControlModifier | Qt.ShiftModifier)
        check(match_line(editor) == 2, "Shift+Ctrl+G wraps from the first match to the last (line %d)" % match_line(editor))
        key(editor, Qt.Key_F3)
        check(match_line(editor) == 0, "F3 in the editor wraps to the first match (line %d)" % match_line(editor))
        key(editor, Qt.Key_F3, Qt.ShiftModifier)
        check(match_line(editor) == 2, "Shift+F3 in the editor wraps to the last match (line %d)" % match_line(editor))
        key(editor, Qt.Key_Escape)
        check(not find_bar.isVisible(), "Esc in the editor closes the find bar")
        key(editor, Qt.Key_F3)
        check(find_bar.isVisible() and match_line(editor) == 0,
              "F3 with the bar closed reopens it with the last search and wraps (line %d)" % match_line(editor))
        check(find_field.text() == "foo", "the reopened bar keeps the last search (%r)" % find_field.text())
        key(editor, Qt.Key_Escape)
        # Hiding the bar relays the panel out on the next event-loop turn.
        yield ("sleep", SETTLE_MS)
        check(snippet_value() == good, "finding leaves the knob value alone (%r)" % snippet_value())

        ls = editor.fontMetrics().lineSpacing()
        handle = handle_of(panel)
        require(handle is not None, "the panel has exactly one visible resize handle")
        check(handle.y() == editor.y() + editor.height(), "the handle sits right at the editor's bottom edge (handle %d, editor %d + %d)" % (handle.y(), editor.y(), editor.height()))
        check(0 < handle.height() <= 16, "the handle is a thin strip (%d px)" % handle.height())
        check(handle.cursor().shape() == Qt.CursorShape.SizeVerCursor, "the handle shows the vertical-resize cursor")

        editor.setPlainText("a;\nb;\nc;")
        yield ("sleep", SETTLE_MS)
        short_height = editor.height()
        check(MIN_AUTO_LINES * ls <= short_height < (MIN_AUTO_LINES + 2) * ls + 40,
              "3 lines give the ~%d-line minimum height (%d px, line %d px)" % (MIN_AUTO_LINES, short_height, ls))
        editor.setPlainText("\n".join("float v%d = %d;" % (i, i) for i in range(12)))
        yield ("sleep", SETTLE_MS)
        check(editor.height() > short_height, "12 lines grow the editor past the minimum (%d px)" % editor.height())
        editor.setPlainText("\n".join("float v%d = %d;" % (i, i) for i in range(30)))
        yield ("sleep", SETTLE_MS)
        capped_height = editor.height()
        editor.setPlainText("\n".join("float v%d = %d;" % (i, i) for i in range(40)))
        yield ("sleep", SETTLE_MS)
        check(editor.height() == capped_height, "40 lines stop at the cap (%d px, 30 lines gave %d)" % (editor.height(), capped_height))
        check(capped_height < (MAX_AUTO_LINES + 2) * ls + 40 and capped_height >= MAX_AUTO_LINES * ls,
              "the cap is about %d lines (%d px, line %d px)" % (MAX_AUTO_LINES, capped_height, ls))
        check(editor.verticalScrollBar().maximum() > 0, "past the cap the editor scrolls")
        shot("m954-capped.png")

        editor.setPlainText(good)
        yield ("sleep", SETTLE_MS)
        handle.setProperty("editorHeight", EXPLICIT_HEIGHT)
        yield ("sleep", SETTLE_MS)
        check(editor.height() == EXPLICIT_HEIGHT, "the handle sets an explicit height (%d)" % editor.height())
        editor.setPlainText("\n".join("float v%d = %d;" % (i, i) for i in range(40)))
        yield ("sleep", SETTLE_MS)
        check(editor.height() == EXPLICIT_HEIGHT, "the explicit height overrides the line count (%d)" % editor.height())
        check(wrangle.getParam("snippet").getValue() == good, "resizing and pasting leave the knob value alone")
        editor.setPlainText(good)
        yield ("sleep", SETTLE_MS)

        commit(editor)
        ok = yield ("until", lambda: snippet_value() == good, POLL_TIMEOUT_S)
        require(ok, "the knob holds the good snippet before the pop-out check (%r)" % snippet_value())
        popout_lines = ["float popped = 1;", "@P.x += popped;"]
        popout_text = "\n".join(popout_lines)

        def popout_windows():
            found = []
            for w in QApplication.allWidgets():
                try:
                    if w.objectName() == "kernelCodeWindow" and w.isVisible():
                        found.append(hold(w))
                except RuntimeError:
                    continue
            return found

        expand = [hold(b) for b in editor.findChildren(QToolButton) if b.objectName() == "kernelCodeExpand"]
        require(len(expand) == 1, "the inline editor has one expand button")
        check(expand[0].isVisible(), "the expand button is visible")
        expand[0].click()
        ok = yield ("until", lambda: len(popout_windows()) == 1, POLL_TIMEOUT_S)
        require(ok, "the expand button opens one pop-out window")
        yield ("sleep", SETTLE_MS)
        popout = popout_windows()[0]
        check(": " in popout.windowTitle() and popout.windowTitle().split(": ")[0] == wrangle.getLabel(),
              "the pop-out title names the node and the knob (%r)" % popout.windowTitle())
        check(popout.width() <= SCREEN_W and popout.height() <= SCREEN_H,
              "the pop-out fits the %dx%d screen (%dx%d)" % (SCREEN_W, SCREEN_H, popout.width(), popout.height()))
        pop_editors = [hold(e) for e in popout.findChildren(QPlainTextEdit) if e.objectName() == "kernelCodeEdit"]
        require(len(pop_editors) == 1, "the pop-out holds one kernel code editor")
        pop_editor = pop_editors[0]
        check(pop_editor.toPlainText() == good, "the pop-out starts with the knob's text")
        pop_status = named_child(popout, QLabel, "kernelCodeStatus")
        require(pop_status is not None, "the pop-out has one error row")
        pop_layout = popout.layout()
        margins = pop_layout.contentsMargins()
        fill_height = popout.height() - margins.top() - margins.bottom() - pop_status.height() - pop_layout.spacing()
        check(pop_editor.y() == margins.top() and abs(pop_editor.height() - fill_height) <= 2,
              "the pop-out editor fills the window above the error row (top %d, %d px, expected %d)"
              % (pop_editor.y(), pop_editor.height(), fill_height))
        check(pop_status.isVisible() and 0 < pop_status.height() <= 2 * pop_status.fontMetrics().height(),
              "the pop-out error row is one line high (%d px)" % pop_status.height())
        pop_geometry = (pop_editor.y(), pop_editor.height(), pop_status.height())
        type_lines(pop_editor, BROKEN_LINES)
        ok = yield ("until", lambda: pop_status.text() != "", DIAGNOSIS_TIMEOUT_S)
        check(ok, "a broken snippet shows its error in the pop-out (%r)" % pop_status.text())
        check((pop_editor.y(), pop_editor.height(), pop_status.height()) == pop_geometry,
              "the error neither moves nor resizes the pop-out editor or its error row (%r, was %r)"
              % ((pop_editor.y(), pop_editor.height(), pop_status.height()), pop_geometry))
        shot("m954-popout-error.png")
        type_lines(pop_editor, popout_lines)
        yield ("sleep", SETTLE_MS)
        check(editor.toPlainText() == popout_text, "the inline editor follows the pop-out (%r)" % editor.toPlainText())
        check(snippet_value() == good, "typing in the pop-out does not change the knob (%r)" % snippet_value())
        shot("m954-popout.png")

        pop_find = named_child(popout, QWidget, "kernelFindBar")
        pop_field = named_child(popout, QLineEdit, "kernelFindField")
        require(pop_find is not None and pop_field is not None, "the pop-out has one find bar with a find field")
        key(pop_editor, Qt.Key_F, Qt.ControlModifier)
        check(pop_find.isVisible(), "Ctrl+F opens the pop-out's find bar")
        QTest.keyClicks(pop_field, "popped")
        QApplication.processEvents()
        check(pop_find.height() <= 3 * pop_field.height(), "the pop-out find bar is a compact row (%d px)" % pop_find.height())
        check(pop_editor.y() == margins.top(), "opening the find bar keeps the pop-out editor's top (%d)" % pop_editor.y())
        pop_editor.setFocus()
        cursor = pop_editor.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.End)
        pop_editor.setTextCursor(cursor)
        key(pop_editor, Qt.Key_G, Qt.ControlModifier)
        check(match_line(pop_editor) == 0, "Ctrl+G in the pop-out wraps to the first match (line %d)" % match_line(pop_editor))
        key(pop_editor, Qt.Key_F3)
        check(match_line(pop_editor) == 1, "F3 in the pop-out selects the next match (line %d)" % match_line(pop_editor))
        key(pop_field, Qt.Key_G, Qt.ControlModifier | Qt.ShiftModifier)
        check(match_line(pop_editor) == 0,
              "Shift+Ctrl+G in the pop-out's find field selects the previous match (line %d)" % match_line(pop_editor))
        key(pop_field, Qt.Key_F3, Qt.ShiftModifier)
        check(match_line(pop_editor) == 1, "Shift+F3 in the pop-out's find field wraps to the last match (line %d)"
              % match_line(pop_editor))
        key(pop_field, Qt.Key_Escape)
        check(not pop_find.isVisible(), "Esc closes the pop-out's find bar")
        check(snippet_value() == good, "finding in the pop-out leaves the knob alone (%r)" % snippet_value())

        commit(pop_editor)
        ok = yield ("until", lambda: snippet_value() == popout_text, POLL_TIMEOUT_S)
        check(ok, "Ctrl+Enter in the pop-out commits the knob (%r)" % snippet_value())
        check(editor.toPlainText() == popout_text, "the inline editor shows the committed text")
        check(pop_editor.toPlainText() == popout_text, "the pop-out keeps the committed text")

        undo = button_with_tip(panel, "Undo the last change")
        require(undo is not None and undo.isEnabled(), "the panel's undo button is enabled after the pop-out edit")
        undo.click()
        ok = yield ("until", lambda: snippet_value() == good, POLL_TIMEOUT_S)
        check(ok, "one undo reverts the pop-out edit (%r)" % snippet_value())
        ok = yield ("until", lambda: editor.toPlainText() == good and pop_editor.toPlainText() == good, POLL_TIMEOUT_S)
        check(ok, "both editors follow the undone value")

        expand[0].click()
        yield ("sleep", SETTLE_MS)
        check(len(popout_windows()) == 1, "pressing expand again keeps one pop-out window (%d)" % len(popout_windows()))

        close_all_panels()
        ok = yield ("until", lambda: len(popout_windows()) == 0, POLL_TIMEOUT_S)
        check(ok, "closing the panel closes the pop-out window")
        yield ("sleep", SETTLE_MS)

        project = os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", os.getcwd()), PROJECT_NAME)
        script_name = wrangle.getScriptName()
        require(app.saveProjectAs(project), "save the project to " + project)
        reset, asked = dismissing_dialogs(app.resetProject)
        require(reset, "reset the project (dialogs: %r)" % (asked,))
        yield ("sleep", SETTLE_MS)
        reloaded, asked = dismissing_dialogs(lambda: app.loadProject(project))
        require(reloaded is not None and not asked, "reopen %s (dialogs: %r)" % (project, asked))
        wrangle = reloaded.getNode(script_name)
        require(wrangle is not None, "the GeoWrangle is back after reopening")
        yield ("sleep", SETTLE_MS)
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen after reopening")
        close_all_panels()
        open_wrangle_panel(graph)
        ok = yield ("until", lambda: panel_of_wrangle() is not None, POLL_TIMEOUT_S)
        require(ok, "reopen the GeoWrangle's settings panel")
        yield ("sleep", SETTLE_MS)
        panel = panel_of_wrangle()
        editor = editor_of(panel)
        require(editor is not None, "the reopened panel has one visible kernel code editor")
        check(editor.height() == EXPLICIT_HEIGHT, "the explicit height is restored from the project (%d)" % editor.height())
        shot("m954-height-restored.png")

        handle = handle_of(panel)
        require(handle is not None, "the reopened panel has one visible resize handle")
        handle.setProperty("editorHeight", 0)
        yield ("sleep", SETTLE_MS)
        check(editor.height() != EXPLICIT_HEIGHT and editor.height() >= MIN_AUTO_LINES * ls,
              "clearing the explicit height gives the automatic one back (%d)" % editor.height())

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
