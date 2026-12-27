"""Signature help and hover documentation in the kernel code editor of a GeoWrangle's snippet knob.

Graph: GeoPrimitive -> GeoWrangle under test -> Viewer1.

Checks that typing removepoint( opens the signature popup with the first parameter bold, that a comma
moves the bold to the second parameter and shows its description, that ) closes it, that a function
with several overloads lists them all and Down cycles the highlight without moving the cursor, that
accepting a function in completion opens it, that a nested call hands back to the outer one, that an
unknown nested call hides it until that call closes, that typing a string argument keeps it, that an
empty argument after a comma ranks the overload that has it first, that Esc
closes it and Ctrl+Shift+Space reopens it, and that hovering a function, an attribute, a builtin
variable and a type shows their documentation while a word in a comment shows none. In the pop-out
editor, removepoint( opens that editor's own signature popup and hovering shows the same docs. Over
a word marked with an error, the hover shows the error message rather than the word's docs.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
TOOLTIP_GONE_MS = 700
STARTUP_TIMEOUT_S = 60.0
POPUP_NAME = "kernelSignaturePopup"
TEXT_NAME = "kernelSignatureText"
COMPLETION_NAME = "kernelCompletionPopup"
START_SNIPPET = "v@Cd = {1, 0, 0};"
HOVER_SNIPPET = "vector v = @P; float f = @Frame; removepoint(0, 0); // removepoint"
ERROR_SNIPPET = "float g = 1; removepoint(0, 0, 0, 0, 0);"
DIAGNOSIS_TIMEOUT_S = 15.0

try:
    from guitest import (check, close_all_panels, finish, node_error, plugin_problem, require, run, shot, viewer_up,
                         widgets_of)
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, Qt
    from PySide6.QtGui import QCursor, QHelpEvent, QTextCharFormat, QTextCursor
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QApplication, QLabel, QLineEdit, QPlainTextEdit, QToolButton, QToolTip, QTreeWidget,
                                   QWidget)

    held = []

    def hold(w):
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    grid = app.createNode("GeoPrimitive")
    require(grid is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    wrangle = app.createNode("GeoWrangle")
    require(wrangle is not None, "create the GeoWrangle under test", plugin_problem("GeoWrangle"))
    require(wrangle.connectInput(0, grid), "connect the GeoWrangle to the GeoPrimitive")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    grid.setPosition(0, 0)
    wrangle.setPosition(0, 100)
    viewer.setPosition(0, 220)
    wrangle.getParam("snippet").setValue(START_SNIPPET)

    def scene_view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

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

    def signature_popup_of(editor):
        found = [hold(p) for p in editor.findChildren(QWidget) if p.objectName() == POPUP_NAME]
        return found[0] if len(found) == 1 else None

    def completion_popup_of(editor):
        found = [hold(p) for p in editor.findChildren(QTreeWidget) if p.objectName() == COMPLETION_NAME]
        return found[0] if len(found) == 1 else None

    def popout_windows():
        found = []
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "kernelCodeWindow" and w.isVisible():
                    found.append(hold(w))
            except RuntimeError:
                continue
        return found

    def text_of(popup):
        labels = [hold(l) for l in popup.findChildren(QLabel) if l.objectName() == TEXT_NAME]
        return labels[0].text() if len(labels) == 1 else ""

    def clear(editor):
        editor.setFocus()
        QTest.keyClick(editor, Qt.Key_A, Qt.ControlModifier)
        QTest.keyClick(editor, Qt.Key_Delete)
        QApplication.processEvents()

    def type_text(editor, text):
        clear(editor)
        QTest.keyClicks(editor, text)
        QApplication.processEvents()

    def type_more(editor, text):
        QTest.keyClicks(editor, text)
        QApplication.processEvents()

    def key(editor, k, modifiers=Qt.NoModifier):
        QTest.keyClick(editor, k, modifiers)
        QApplication.processEvents()

    def hover(editor, index):
        """Sends the viewport the tool-tip event a mouse rest over character index raises, and returns
        the tool tip shown, or "" when none is."""
        cursor = editor.textCursor()
        cursor.setPosition(index)
        rect = editor.cursorRect(cursor)
        pos = QPoint(rect.left() + 2, rect.center().y())
        viewport = editor.viewport()
        # A tool tip hides on a mouse move outside its word, so the real pointer must rest on the word too.
        QCursor.setPos(viewport.mapToGlobal(pos))
        QApplication.processEvents()
        event = QHelpEvent(QEvent.ToolTip, pos, viewport.mapToGlobal(pos))
        QApplication.sendEvent(viewport, event)
        QApplication.processEvents()
        return QToolTip.text() if QToolTip.isVisible() else ""

    def steps():
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the GeoWrangle")
        ok = yield ("until", lambda: scene_view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows the GeoWrangle's geometry in the 3D view")
        ok = yield ("until", lambda: node_error(wrangle) == "", POLL_TIMEOUT_S)
        check(ok, "the wrangle cooks without an error (%r)" % node_error(wrangle))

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
        popup = signature_popup_of(editor)
        require(popup is not None, "the editor owns one signature popup named %s" % POPUP_NAME)
        completion = completion_popup_of(editor)
        require(completion is not None, "the editor owns one completion popup")
        check(not popup.isVisible(), "the signature popup is closed before anything is typed")

        type_text(editor, "removepoint(")
        text = text_of(popup)
        check(popup.isVisible(), "typing removepoint( opens the signature popup")
        check("int removepoint(" in text and "<b>int geometry</b>" in text,
              "the popup shows removepoint's signature with geometry bold (%r)" % text)
        check("Marks a point for removal" in text, "the popup shows the function summary (%r)" % text[:200])
        check(not popup.hasFocus() and not popup.isActiveWindow(), "the popup takes no focus")
        check(editor.toPlainText() == "removepoint()", "typing ( still closes the pair (%r)" % editor.toPlainText())

        type_more(editor, "0, ")
        text = text_of(popup)
        check(popup.isVisible() and "<b>int point</b>" in text and "<b>int geometry</b>" not in text,
              "after 0, the second parameter is bold (%r)" % text)
        check("Index of the point to remove." in text, "the second parameter's description is shown (%r)" % text)
        yield ("sleep", SETTLE_MS)
        shot("m956-signature-popup.png")

        key(editor, Qt.Key_ParenRight)
        check(editor.toPlainText() == "removepoint(0, )", ") steps over the closing parenthesis (%r)" % editor.toPlainText())
        check(not popup.isVisible(), ") at the call's depth closes the popup")

        type_text(editor, "nearpoint(")
        text = text_of(popup)
        check(popup.isVisible() and text.count("nearpoint(") == 2 and "float maxdistance" in text,
              "a function with two overloads lists both (%r)" % text)
        check("1 of 2" in text, "the first overload is highlighted (%r)" % text)
        position = editor.textCursor().position()
        key(editor, Qt.Key_Down)
        text = text_of(popup)
        check("2 of 2" in text and "<b>int geometry</b>" in text, "Down highlights the second overload (%r)" % text)
        check(editor.textCursor().position() == position and editor.toPlainText() == "nearpoint()",
              "Down cycling leaves the cursor and text alone (%r)" % editor.toPlainText())
        key(editor, Qt.Key_Up)
        check("1 of 2" in text_of(popup), "Up highlights the first overload again")

        key(editor, Qt.Key_Escape)
        check(not popup.isVisible(), "Esc closes the popup")
        check(editor.toPlainText() == "nearpoint()", "Esc leaves the text alone (%r)" % editor.toPlainText())
        key(editor, Qt.Key_Space, Qt.ControlModifier | Qt.ShiftModifier)
        check(popup.isVisible() and "nearpoint(" in text_of(popup), "Ctrl+Shift+Space reopens the popup inside the call")
        check(editor.toPlainText() == "nearpoint()", "Ctrl+Shift+Space types nothing (%r)" % editor.toPlainText())

        type_text(editor, "removepo")
        check(completion.isVisible(), "typing removepo opens the completion list")
        key(editor, Qt.Key_Tab)
        check(editor.toPlainText() == "removepoint()", "Tab accepts removepoint() (%r)" % editor.toPlainText())
        check(popup.isVisible() and "<b>int geometry</b>" in text_of(popup),
              "accepting a function in completion opens its signature")

        type_text(editor, "clamp(fit(0, ")
        text = text_of(popup)
        check(popup.isVisible() and "fit(" in text and "<b>float sourceMin</b>" in text,
              "inside a nested call the popup shows the inner function (%r)" % text)
        key(editor, Qt.Key_ParenRight)
        text = text_of(popup)
        check(popup.isVisible() and "clamp(" in text and "<b>int value</b>" in text,
              "after the inner ) the popup returns to the outer call (%r)" % text)
        type_more(editor, "zq(")
        check(not popup.isVisible(), "inside an unknown call nested in clamp the popup steps aside")
        key(editor, Qt.Key_ParenRight)
        text = text_of(popup)
        check(popup.isVisible() and "clamp(" in text,
              "after the unknown call's ) the popup returns to clamp (%r)" % text)

        type_text(editor, "sprintf(")
        type_more(editor, '"%d')
        text = text_of(popup)
        check(popup.isVisible() and "<b>string format</b>" in text,
              "typing a string argument keeps the popup open (%r)" % text)

        type_text(editor, "atan(0, ")
        text = text_of(popup)
        check(popup.isVisible() and "<b>float x</b>" in text,
              "after atan(0, the two-argument overload leads with its second parameter bold (%r)" % text)

        type_text(editor, HOVER_SNIPPET)
        check(editor.toPlainText() == HOVER_SNIPPET, "the hover snippet is typed (%r)" % editor.toPlainText())
        check(not popup.isVisible() and not completion.isVisible(), "no popup is left open after the snippet")
        yield ("sleep", SETTLE_MS)

        function_tip = hover(editor, HOVER_SNIPPET.index("removepoint"))
        check("int removepoint(int geometry, int point)" in function_tip and "Marks a point for removal" in function_tip
              and "see Help for all overloads" in function_tip,
              "hovering removepoint shows its signature, summary and the Help hint (%r)" % function_tip)
        yield ("sleep", SETTLE_MS)
        shot("m956-hover-tooltip.png")

        attribute_index = HOVER_SNIPPET.index("@P") + 1
        ok = yield ("until", lambda: "point attribute of input 0" in hover(editor, attribute_index), POLL_TIMEOUT_S)
        attribute_tip = hover(editor, attribute_index)
        check(ok and "vector" in attribute_tip and "Position of a point." in attribute_tip,
              "hovering @P shows its type, class and meaning (%r)" % attribute_tip)

        frame_tip = hover(editor, HOVER_SNIPPET.index("@Frame") + 1)
        check("float @Frame" in frame_tip and "The current frame number." in frame_tip,
              "hovering Frame shows its type and meaning (%r)" % frame_tip)

        type_tip = hover(editor, HOVER_SNIPPET.index("vector"))
        check("<b>vector</b>" in type_tip and "Three floats" in type_tip,
              "hovering vector shows its one-line description (%r)" % type_tip)

        QToolTip.hideText()
        yield ("sleep", TOOLTIP_GONE_MS)
        check(not QToolTip.isVisible(), "no tool tip is up before the comment is hovered")
        comment_tip = hover(editor, HOVER_SNIPPET.rindex("removepoint"))
        check(comment_tip == "", "hovering a word inside a comment shows nothing (%r)" % comment_tip)
        QToolTip.hideText()

        clear(editor)
        expand = [hold(b) for b in editor.findChildren(QToolButton) if b.objectName() == "kernelCodeExpand"]
        require(len(expand) == 1, "the inline editor has one expand button")
        expand[0].click()
        ok = yield ("until", lambda: len(popout_windows()) == 1, POLL_TIMEOUT_S)
        require(ok, "the expand button opens one pop-out window")
        yield ("sleep", SETTLE_MS)
        popout = popout_windows()[0]
        pop_editors = [hold(e) for e in popout.findChildren(QPlainTextEdit) if e.objectName() == "kernelCodeEdit"]
        require(len(pop_editors) == 1, "the pop-out holds one kernel code editor")
        pop_editor = pop_editors[0]
        pop_popup = signature_popup_of(pop_editor)
        require(pop_popup is not None, "the pop-out editor owns its own signature popup")
        popout.activateWindow()
        QApplication.processEvents()
        type_text(pop_editor, "removepoint(")
        text = text_of(pop_popup)
        check(pop_popup.isVisible() and "<b>int geometry</b>" in text,
              "typing removepoint( in the pop-out opens its signature popup (%r)" % text)
        check(not popup.isVisible(), "the inline editor's popup stays closed while the pop-out is typed in")
        key(pop_editor, Qt.Key_Escape)
        check(not pop_popup.isVisible(), "Esc closes the pop-out's signature popup")
        yield ("sleep", SETTLE_MS)
        pop_tip = hover(pop_editor, 0)
        check("int removepoint(int geometry, int point)" in pop_tip and "Marks a point for removal" in pop_tip,
              "hovering removepoint in the pop-out shows its documentation (%r)" % pop_tip)
        QToolTip.hideText()
        clear(pop_editor)
        popout.close()
        ok = yield ("until", lambda: len(popout_windows()) == 0, POLL_TIMEOUT_S)
        check(ok, "the pop-out window closes")

        status = [hold(l) for l in panel.findChildren(QLabel) if l.objectName() == "kernelCodeStatus"]
        require(len(status) == 1, "the panel has one kernel code status label")
        status = status[0]

        def wave_marks():
            # Copy each cursor: the one a selection hands out dies with the selection.
            return [QTextCursor(sel.cursor) for sel in editor.extraSelections()
                    if sel.format.underlineStyle() == QTextCharFormat.UnderlineStyle.WaveUnderline]

        type_text(editor, ERROR_SNIPPET)
        # The error row keeps the previous text's error until the new diagnosis lands, so wait for the mark.
        ok = yield ("until", lambda: any(m.hasSelection() for m in wave_marks()) and ": " in status.text(), DIAGNOSIS_TIMEOUT_S)
        require(ok, "the broken call is diagnosed (%r)" % status.text())
        message = status.text().split(": ", 1)[1]
        marks = wave_marks()
        require(len(marks) == 1, "the error is underlined once (%d)" % len(marks))
        mark_begin = marks[0].selectionStart()
        mark_end = marks[0].selectionEnd()
        marked = ERROR_SNIPPET[mark_begin:mark_end]
        check("removepoint" in marked, "the mark covers the documented function name (%r)" % marked)
        yield ("sleep", SETTLE_MS)
        error_tip = hover(editor, mark_begin)
        check(error_tip == message, "hovering the marked word shows the error, not its docs (%r vs %r)" % (error_tip, message))
        check("Marks a point for removal" not in error_tip, "the docs do not show over the mark (%r)" % error_tip)
        QToolTip.hideText()
        yield ("sleep", TOOLTIP_GONE_MS)
        type_tip = hover(editor, ERROR_SNIPPET.index("float"))
        check("<b>float</b>" in type_tip, "a word outside the mark still shows its docs (%r)" % type_tip)

        QToolTip.hideText()
        clear(editor)
        close_all_panels()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
