"""The ImageWrangle snippet editor, driven through the panel's own widgets.

Graph: Constant -> ImageWrangle -> Viewer1.

States, each with a screenshot named m484-<state>.png:
  - panel: the settings panel fits the 1920x1080 screen and shows the snippet editor;
  - typed: a multi-line snippet typed key by key into the editor keeps its newlines in the knob;
  - created: pressing Create Parameters adds a "Gain" control, and the node shows no error;
  - gain-low, gain-high: typing a value into the Gain field changes the pixel the viewer draws;
  - broken: a snippet with a syntax error shows "line N, column M" on the node and in the viewer;
  - fixed: the repaired snippet clears the error and the viewer draws the earlier pixel again;
  - rebroken: undoing the repair brings the error back on the node and in the viewer, and redoing it
    clears both again;
  - ramp: a chramp call plus Create Parameters adds a curve parameter, listed as "Falloff", and
    leaves Gain's value alone;
  - undone: the panel's undo button removes the curve parameter and keeps Gain;
  - cpu: with a GPU in the run, a snippet the GPU cannot run gives the node the "Ran on the CPU"
    message, which is information and so not drawn over the picture, and a snippet that can clears
    it. Without a GPU the message never shows; the script says which branch
    ran, and NATRON_TEST_REQUIRE_GPU makes the missing message a failure.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
CPU_MESSAGE_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
SCREEN_W = 1920
SCREEN_H = 1080
PIXEL_STEP = 12
BASE_GREY = 0.25

SNIPPET_LINES = ['float g = ch("gain");', "@Cd *= g;"]
BROKEN_LINES = ['float g = ch("gain");', "@Cd *= g *;"]
RAMP_LINES = ['float g = ch("gain");', 'float r = chramp("falloff", 0.5);', "@Cd *= g;"]
CPU_ONLY_LINES = ['float w[] = {1, 1};', '@Cd *= w[0] * ch("gain");']

try:
    from guitest import (OUT, check, class_name, close_all_panels, finish, plugin_problem, report, require, run,
                         shot, viewer_centre_colour, viewer_messages, viewer_up, widgets_of)
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, Qt
    from PySide6.QtGui import QFocusEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QAbstractButton, QApplication, QLabel, QLineEdit, QTabWidget, QTextEdit,
                                   QTreeWidget)

    held = []

    def hold(w):
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    constant = app.createNode("Constant")
    require(constant is not None, "create Constant", plugin_problem("Constant"))
    constant.getParam("color").set(BASE_GREY, BASE_GREY, BASE_GREY, 1.0)
    wrangle = app.createNode("ImageWrangle")
    require(wrangle is not None, "create ImageWrangle", plugin_problem("ImageWrangle"))
    require(wrangle.getParam("snippet") is not None, "ImageWrangle has a snippet parameter")
    require(wrangle.connectInput(0, constant), "connect the ImageWrangle to the Constant")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    constant.setPosition(0, 0)
    wrangle.setPosition(0, 100)
    viewer.setPosition(0, 220)

    def snippet_value():
        return wrangle.getParam("snippet").getValue()

    def message():
        return wrangle.getPersistentMessage() or ""

    def error_message():
        from guitest import node_error
        return node_error(wrangle)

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

    def show_page(panel, label):
        for tabs in panel.findChildren(QTabWidget):
            if not tabs.isVisible():
                continue
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == label:
                    tabs.tabBar().setCurrentIndex(i)
                    QApplication.processEvents()
                    return True
        return False

    def editor_of(panel):
        found = [hold(e) for e in panel.findChildren(QTextEdit) if e.isVisible()]
        return found[0] if len(found) == 1 else None

    def button_named(panel, text):
        found = [hold(b) for b in panel.findChildren(QAbstractButton) if b.isVisible() and b.text() == text]
        return found[0] if len(found) == 1 else None

    def button_with_tip(panel, text):
        found = [hold(b) for b in panel.findChildren(QAbstractButton) if text in b.toolTip()]
        return found[0] if found else None

    def undo_button(panel):
        return button_with_tip(panel, "Undo the last change")

    def curve_names(panel):
        """The names the visible curve lists show, one list row per curve."""
        names = []
        for tree in panel.findChildren(QTreeWidget):
            try:
                if tree.isVisible():
                    names += [tree.topLevelItem(i).text(0) for i in range(tree.topLevelItemCount())]
            except RuntimeError:
                continue
        return names

    def label_visible(panel, text):
        return label_widget(panel, text) is not None

    def label_widget(panel, text):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.text().strip().rstrip(":") == text:
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def field_beside(panel, text):
        """The line edit on the same row as the label, to its right."""
        label = label_widget(panel, text)
        if label is None:
            return None
        origin = label.mapToGlobal(QPoint(0, 0))
        mid = origin.y() + label.height() // 2
        best = None
        for e in panel.findChildren(QLineEdit):
            if not e.isVisible() or not e.isEnabled():
                continue
            top = e.mapToGlobal(QPoint(0, 0))
            if top.x() >= origin.x() + label.width() - 1 and top.y() <= mid <= top.y() + e.height():
                if best is None or top.x() < best[0]:
                    best = (top.x(), e)
        return hold(best[1]) if best else None

    def commit(editor):
        editor.clearFocus()
        QApplication.processEvents()
        if snippet_value() != editor.toPlainText():
            QApplication.sendEvent(editor, QFocusEvent(QEvent.FocusOut, Qt.OtherFocusReason))
            QApplication.processEvents()

    def type_lines(editor, lines):
        editor.setFocus()
        QTest.keyClick(editor, Qt.Key_A, Qt.ControlModifier)
        QTest.keyClick(editor, Qt.Key_Delete)
        for i, line in enumerate(lines):
            if i:
                QTest.keyClick(editor, Qt.Key_Return)
            QTest.keyClicks(editor, line)
        QApplication.processEvents()

    def type_into(field, text):
        field.setFocus()
        field.selectAll()
        QTest.keyClicks(field, text)
        QTest.keyClick(field, Qt.Key_Return)
        QApplication.processEvents()

    def drawn_green():
        c = viewer_centre_colour()
        return None if c is None else c[1]

    def drawn_differs_from(previous):
        g = drawn_green()
        return g is not None and abs(g - previous) >= PIXEL_STEP

    def drawn_near(target):
        g = drawn_green()
        return g is not None and abs(g - target) < PIXEL_STEP // 2

    def panel_fits(panel):
        origin = panel.mapToGlobal(QPoint(0, 0))
        return (origin.x() >= 0 and origin.y() >= 0 and origin.x() + panel.width() <= SCREEN_W
                and origin.y() + panel.height() <= SCREEN_H)

    def steps():
        require(viewer.connectInput(0, wrangle), "connect the Viewer to the ImageWrangle")
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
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
        require(ok, "open the ImageWrangle's settings panel")
        panel = panel_of_wrangle()
        yield ("sleep", SETTLE_MS)
        require(show_page(panel, "Controls") or editor_of(panel) is not None, "the Controls page is shown")
        editor = editor_of(panel)
        require(editor is not None, "the panel has exactly one visible snippet editor")
        check(panel_fits(panel), "the panel fits the %dx%d screen (at %r, %dx%d)"
              % (SCREEN_W, SCREEN_H, panel.mapToGlobal(QPoint(0, 0)).toTuple(), panel.width(), panel.height()))
        check(button_named(panel, "Create Parameters") is not None, "the panel has a Create Parameters button")
        check(message() == "", "an empty snippet shows no message (%r)" % message())
        shot("m484-panel.png")

        # Typed state.
        type_lines(editor, SNIPPET_LINES)
        commit(editor)
        expected = "\n".join(SNIPPET_LINES)
        check(editor.toPlainText() == expected, "the editor holds the typed lines (%r)" % editor.toPlainText())
        ok = yield ("until", lambda: snippet_value() == expected, POLL_TIMEOUT_S)
        check(ok, "the newlines survive in the snippet knob (%r)" % snippet_value())
        check(snippet_value().count("\n") == len(SNIPPET_LINES) - 1, "the knob value has %d line break(s)" % (len(SNIPPET_LINES) - 1))
        shot("m484-typed.png")

        # Created state.
        check(wrangle.getParam("gain") is None, "no gain parameter before Create Parameters")
        button_named(panel, "Create Parameters").click()
        ok = yield ("until", lambda: wrangle.getParam("gain") is not None, POLL_TIMEOUT_S)
        require(ok, "Create Parameters adds the gain parameter")
        check(show_page(panel, "User"), "the panel has a User page")
        ok = yield ("until", lambda: label_visible(panel, "Gain"), POLL_TIMEOUT_S)
        check(ok, "a Gain control is shown on the User page")
        ok = yield ("until", lambda: error_message() == "", POLL_TIMEOUT_S)
        check(ok, "no error after creating the parameter (%r)" % error_message())
        yield ("sleep", SETTLE_MS)
        shot("m484-created.png")

        # Gain typed into the control.
        field = field_beside(panel, "Gain")
        require(field is not None, "the Gain control has an input field")
        type_into(field, "0.5")
        ok = yield ("until", lambda: abs(wrangle.getParam("gain").getValue() - 0.5) < 1e-6, POLL_TIMEOUT_S)
        check(ok, "typing 0.5 sets gain (%r)" % wrangle.getParam("gain").getValue())
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: drawn_green() is not None, POLL_TIMEOUT_S)
        low = drawn_green()
        check(ok, "the viewer draws a pixel at gain 0.5 (%r)" % (viewer_centre_colour(),))
        shot("m484-gain-low.png")
        type_into(field, "2")
        ok = yield ("until", lambda: abs(wrangle.getParam("gain").getValue() - 2.0) < 1e-6, POLL_TIMEOUT_S)
        check(ok, "typing 2 sets gain (%r)" % wrangle.getParam("gain").getValue())
        ok = yield ("until", lambda: low is not None and drawn_differs_from(low), POLL_TIMEOUT_S)
        high = drawn_green()
        check(ok and high is not None and low is not None and high > low,
              "the viewer pixel follows the gain: %r at 0.5, %r at 2" % (low, high))
        yield ("sleep", SETTLE_MS)
        shot("m484-gain-high.png")

        # Broken state.
        show_page(panel, "Controls")
        yield ("sleep", SETTLE_MS)
        editor = editor_of(panel)
        require(editor is not None, "the snippet editor is back on the Controls page")
        type_lines(editor, BROKEN_LINES)
        commit(editor)
        pattern = re.compile(r"line 2, column \d+")
        ok = yield ("until", lambda: pattern.search(error_message()) is not None, POLL_TIMEOUT_S)
        check(ok, "the node's error names line 2 and a column (%r)" % error_message())
        ok = yield ("until", lambda: any(pattern.search(m) for m in viewer_messages()), POLL_TIMEOUT_S)
        check(ok, "the viewer draws the error (%r)" % (viewer_messages(),))
        yield ("sleep", SETTLE_MS)
        shot("m484-broken.png")

        # Fixed state.
        type_lines(editor, SNIPPET_LINES)
        commit(editor)
        ok = yield ("until", lambda: error_message() == "", POLL_TIMEOUT_S)
        check(ok, "the repaired snippet clears the node's error (%r)" % error_message())
        ok = yield ("until", lambda: not any(pattern.search(m) for m in viewer_messages()), POLL_TIMEOUT_S)
        check(ok, "the viewer no longer draws the error (%r)" % (viewer_messages(),))
        ok = yield ("until", lambda: drawn_near(high), POLL_TIMEOUT_S)
        check(ok, "the viewer draws the gain 2 pixel again (%r, wanted %r)" % (drawn_green(), high))
        shot("m484-fixed.png")

        # Rebroken state.
        undo = undo_button(panel)
        require(undo is not None and undo.isEnabled(), "the panel's undo button is enabled after the repair")
        undo.click()
        ok = yield ("until", lambda: snippet_value() == "\n".join(BROKEN_LINES), POLL_TIMEOUT_S)
        check(ok, "undo returns to the broken snippet (%r)" % snippet_value())
        ok = yield ("until", lambda: pattern.search(error_message()) is not None, POLL_TIMEOUT_S)
        check(ok, "undo to the broken snippet shows its error again (%r)" % error_message())
        ok = yield ("until", lambda: any(pattern.search(m) for m in viewer_messages()), POLL_TIMEOUT_S)
        check(ok, "the viewer draws the error again (%r)" % (viewer_messages(),))
        yield ("sleep", SETTLE_MS)
        shot("m484-rebroken.png")
        redo = button_with_tip(panel, "Redo the last change")
        require(redo is not None and redo.isEnabled(), "the panel's redo button is enabled")
        redo.click()
        ok = yield ("until", lambda: snippet_value() == expected, POLL_TIMEOUT_S)
        check(ok, "redo returns to the repaired snippet (%r)" % snippet_value())
        ok = yield ("until", lambda: error_message() == "", POLL_TIMEOUT_S)
        check(ok, "redo clears the node's error (%r)" % error_message())
        ok = yield ("until", lambda: not any(pattern.search(m) for m in viewer_messages()), POLL_TIMEOUT_S)
        check(ok, "redo clears the viewer's error (%r)" % (viewer_messages(),))

        # Ramp state.
        check(wrangle.getParam("falloff") is None, "no falloff parameter before chramp is created")
        type_lines(editor, RAMP_LINES)
        commit(editor)
        ok = yield ("until", lambda: snippet_value() == "\n".join(RAMP_LINES), POLL_TIMEOUT_S)
        check(ok, "the chramp snippet reached the knob")
        button_named(panel, "Create Parameters").click()
        ok = yield ("until", lambda: wrangle.getParam("falloff") is not None, POLL_TIMEOUT_S)
        check(ok, "Create Parameters adds the falloff curve parameter")
        check(abs(wrangle.getParam("gain").getValue() - 2.0) < 1e-6,
              "the existing gain keeps its value (%r)" % wrangle.getParam("gain").getValue())
        show_page(panel, "User")
        ok = yield ("until", lambda: "Falloff" in curve_names(panel), POLL_TIMEOUT_S)
        check(ok, "a Falloff control is shown on the User page (curves %r)" % (curve_names(panel),))
        ok = yield ("until", lambda: error_message() == "", POLL_TIMEOUT_S)
        check(ok, "no error with the ramp in the snippet (%r)" % error_message())
        yield ("sleep", SETTLE_MS)
        shot("m484-ramp.png")

        # Undo state.
        undo = undo_button(panel)
        require(undo is not None and undo.isEnabled(), "the panel's undo button is enabled")
        undo.click()
        ok = yield ("until", lambda: wrangle.getParam("falloff") is None, POLL_TIMEOUT_S)
        check(ok, "undo removes the falloff parameter")
        check(wrangle.getParam("gain") is not None, "undo keeps the gain parameter")
        yield ("sleep", SETTLE_MS)
        shot("m484-undone.png")

        # CPU message.
        show_page(panel, "Controls")
        yield ("sleep", SETTLE_MS)
        editor = editor_of(panel)
        require(editor is not None, "the snippet editor is back on the Controls page")
        type_lines(editor, CPU_ONLY_LINES)
        commit(editor)
        ok = yield ("until", lambda: message().startswith("Ran on the CPU"), CPU_MESSAGE_TIMEOUT_S)
        if ok:
            report("NOTE GPU branch: the node ran the snippet on the CPU and says so")
            check(error_message() == "", "the CPU message is not an error (%r)" % message())
            check(not any(m.startswith("Ran on the CPU") for m in viewer_messages()),
                  "the viewer keeps the CPU message off the picture (%r)" % (viewer_messages(),))
            shot("m484-cpu.png")
            type_lines(editor, SNIPPET_LINES)
            commit(editor)
            ok = yield ("until", lambda: message() == "", POLL_TIMEOUT_S)
            check(ok, "a snippet the GPU can run clears the CPU message (%r)" % message())
        else:
            report("NOTE CPU branch: no 'Ran on the CPU' message in %.0fs, so the run has no usable GPU "
                   "(message %r); the CPU warning checks were skipped" % (CPU_MESSAGE_TIMEOUT_S, message()))
            if os.environ.get("NATRON_TEST_REQUIRE_GPU"):
                check(False, "NATRON_TEST_REQUIRE_GPU is set, so the CPU message must show (%r)" % message())
            shot("m484-cpu.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
