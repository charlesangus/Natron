"""Completion in the kernel code editor of a GeoWrangle's snippet knob, driven by typing into the panel's editor.

Graph: GeoPrimitive -> GeoWrangle (writes a point Cd) -> GeoWrangle under test -> Viewer1.

Checks that two typed letters open the list with the matching function first and that Tab inserts it as a call with the cursor inside the brackets,
that @ offers the Cd the cooked input carries, that the string argument of ch offers a parameter made
by Create Parameters, that typing in a comment opens nothing while Ctrl+Space still does, and that the
pop-out editor completes too.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
POPUP_NAME = "kernelCompletionPopup"
COLOUR_SNIPPET = "v@Cd = {1, 0, 0};"
PARAMETER_SNIPPET = "@P.y += ch(\"amp\");"

try:
    from guitest import (check, close_all_panels, finish, node_error, plugin_problem, require, run, shot, viewer_up,
                         widgets_of)
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QPlainTextEdit, QToolButton, QTreeWidget, QWidget

    held = []

    def hold(w):
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    grid = app.createNode("GeoPrimitive")
    require(grid is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    colour = app.createNode("GeoWrangle")
    require(colour is not None, "create the colouring GeoWrangle", plugin_problem("GeoWrangle"))
    wrangle = app.createNode("GeoWrangle")
    require(wrangle is not None, "create the GeoWrangle under test", plugin_problem("GeoWrangle"))
    require(colour.connectInput(0, grid), "connect the colouring GeoWrangle to the GeoPrimitive")
    require(wrangle.connectInput(0, colour), "connect the GeoWrangle under test to the colouring one")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    grid.setPosition(0, 0)
    colour.setPosition(0, 100)
    wrangle.setPosition(0, 200)
    viewer.setPosition(0, 320)
    colour.getParam("snippet").setValue(COLOUR_SNIPPET)
    wrangle.getParam("snippet").setValue(PARAMETER_SNIPPET)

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

    def popup_of(editor):
        found = [hold(p) for p in editor.findChildren(QTreeWidget) if p.objectName() == POPUP_NAME]
        return found[0] if len(found) == 1 else None

    def rows_of(popup):
        rows = []
        for i in range(popup.topLevelItemCount()):
            item = popup.topLevelItem(i)
            rows.append((item.text(0), item.text(1), item.text(2)))
        return rows

    def clear(editor):
        editor.setFocus()
        QTest.keyClick(editor, Qt.Key_A, Qt.ControlModifier)
        QTest.keyClick(editor, Qt.Key_Delete)
        QApplication.processEvents()

    def type_text(editor, text):
        clear(editor)
        QTest.keyClicks(editor, text)
        QApplication.processEvents()

    def offers_input_cd(editor, popup):
        type_text(editor, "v@")
        return popup.isVisible() and any(name == "Cd" and "point" in detail for name, _, detail in rows_of(popup))

    def steps():
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the GeoWrangle under test")
        ok = yield ("until", lambda: scene_view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows the GeoWrangle's geometry in the 3D view")
        ok = yield ("until", lambda: node_error(colour) == "" and node_error(wrangle) == "", POLL_TIMEOUT_S)
        check(ok, "both wrangles cook without an error (%r, %r)" % (node_error(colour), node_error(wrangle)))

        wrangle.getParam("createParameters").trigger()
        yield ("sleep", SETTLE_MS)
        require(wrangle.getParam("amp") is not None, "Create Parameters adds the amp parameter")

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
        popup = popup_of(editor)
        require(popup is not None, "the editor owns one completion popup named %s" % POPUP_NAME)
        check(not popup.isVisible(), "the popup is closed before anything is typed")

        type_text(editor, "re")
        check(popup.isVisible(), "two typed letters open the popup")
        QTest.keyClicks(editor, "m")
        QApplication.processEvents()
        rows = rows_of(popup)
        check(popup.isVisible() and rows and rows[0][0] == "removepoint",
              "after rem the first row is removepoint (%r)" % (rows[:3],))
        check(bool(rows) and rows[0][1] != "" and rows[0][2] != "",
              "the row shows a kind tag and a detail (%r)" % (rows[:1],))
        yield ("sleep", SETTLE_MS)
        shot("m955-identifier-popup.png")
        QTest.keyClick(editor, Qt.Key_Tab)
        QApplication.processEvents()
        check(editor.toPlainText() == "removepoint()", "Tab accepts removepoint() (%r)" % editor.toPlainText())
        check(editor.textCursor().position() == len("removepoint("),
              "the cursor sits between the brackets (%d)" % editor.textCursor().position())
        check(not popup.isVisible(), "accepting closes the popup")
        QTest.keyClicks(editor, ")")
        QApplication.processEvents()
        check(editor.toPlainText() == "removepoint()" and editor.textCursor().position() == len("removepoint()"),
              "typing ) steps over the auto-inserted bracket (%r)" % editor.toPlainText())

        ok = yield ("until", lambda: offers_input_cd(editor, popup), POLL_TIMEOUT_S)
        check(ok, "after v@ the popup offers the input's point Cd (%r)" % (rows_of(popup)[:8],))
        yield ("sleep", SETTLE_MS)
        shot("m955-attribute-popup.png")
        QTest.keyClick(editor, Qt.Key_Escape)
        QApplication.processEvents()
        check(not popup.isVisible(), "Esc closes the popup")
        check(editor.toPlainText() == "v@", "Esc leaves the text alone (%r)" % editor.toPlainText())

        type_text(editor, "ch(\"")
        names = [name for name, _, _ in rows_of(popup)]
        check(popup.isVisible() and "amp" in names, "inside ch(\" the popup offers amp (%r)" % (names[:8],))
        yield ("sleep", SETTLE_MS)
        shot("m955-parameter-popup.png")
        QTest.keyClick(editor, Qt.Key_Return)
        QApplication.processEvents()
        check(editor.toPlainText() == "ch(\"amp\")", "Enter accepts amp inside the string (%r)" % editor.toPlainText())

        type_text(editor, "// rem")
        yield ("sleep", SETTLE_MS)
        check(not popup.isVisible(), "typing in a comment opens no popup")
        QTest.keyClick(editor, Qt.Key_Space, Qt.ControlModifier)
        QApplication.processEvents()
        check(popup.isVisible(), "Ctrl+Space opens the popup inside a comment")
        QTest.keyClick(editor, Qt.Key_Escape)
        QApplication.processEvents()
        check(not popup.isVisible(), "Esc closes the explicit popup")

        type_text(editor, "x = 1;")
        QTest.keyClick(editor, Qt.Key_Tab)
        QApplication.processEvents()
        check(editor.toPlainText() == "x = 1;" + " " * 2,
              "Tab without a popup still indents (%r)" % editor.toPlainText())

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
        expand[0].click()
        ok = yield ("until", lambda: len(popout_windows()) == 1, POLL_TIMEOUT_S)
        require(ok, "the expand button opens one pop-out window")
        yield ("sleep", SETTLE_MS)
        popout = popout_windows()[0]
        pop_editors = [hold(e) for e in popout.findChildren(QPlainTextEdit) if e.objectName() == "kernelCodeEdit"]
        require(len(pop_editors) == 1, "the pop-out holds one kernel code editor")
        pop_editor = pop_editors[0]
        pop_popup = popup_of(pop_editor)
        require(pop_popup is not None, "the pop-out editor owns its own completion popup")
        type_text(pop_editor, "rem")
        rows = rows_of(pop_popup)
        check(pop_popup.isVisible() and rows and rows[0][0] == "removepoint",
              "the pop-out completes rem to removepoint first (%r)" % (rows[:3],))
        ok = yield ("until", lambda: offers_input_cd(pop_editor, pop_popup), POLL_TIMEOUT_S)
        check(ok, "the pop-out offers the input's point Cd after v@ (%r)" % (rows_of(pop_popup)[:8],))
        QTest.keyClick(pop_editor, Qt.Key_Escape)
        QApplication.processEvents()

        close_all_panels()
        ok = yield ("until", lambda: len(popout_windows()) == 0, POLL_TIMEOUT_S)
        check(ok, "closing the panel closes the pop-out window")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
