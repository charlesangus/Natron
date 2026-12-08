"""Checks that keyboard shortcuts go to the panel under the mouse pointer, with no click.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m733/out GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/m733_pointer_shortcuts.py build/fast/App/Natron'

The node graph is clicked, then the pointer moves over the viewer without a click:
  - viewer-only keys (zoom in, fit) change the viewer's zoom;
  - moving back over the graph, the graph's disable key toggles the selected node;
  - with a text field being edited, the pointer over the viewer, typing lands in the field and the
    viewer's keys do nothing; once the field loses focus the pointer rules again.

Keys are synthetic QKeyEvents sent to the widget that has the Qt focus, as a real key press is; one
that the widget ignores travels up its parents to the main window, which routes it.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 200
SETTLE_MS = 300
STEP_MS = 60
SCALE_TOLERANCE = 1e-6

try:
    from PySide6.QtCore import QEvent, QMetaObject, Qt
    from PySide6.QtGui import QCursor, QKeyEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QMainWindow

    import guitest as gt
    from guitest import check

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    host = app

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def first_visible(class_name):
        found = [w for w in gt.widgets_of(class_name) if w.isVisible()]
        return found[0] if found else None

    def viewer_gl():
        return first_visible("ViewerGL")

    def zoom_scale():
        """Canvas pixels per image pixel on screen, from the viewer's natronCanonicalToWidget property."""
        v = viewer_gl()
        return float(v.property("natronCanonicalToWidget")[2]) if v is not None else None

    def same_scale(a, b):
        return a is not None and b is not None and abs(a - b) <= SCALE_TOLERANCE * max(1.0, abs(a))

    def hover(widget):
        QCursor.setPos(widget.mapToGlobal(widget.rect().center()))

    def send_key(key, modifiers=Qt.NoModifier, text=""):
        """Sends the key to the focus widget, which is where a real key press would be delivered."""
        target = QApplication.focusWidget() or main_window()
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, key, modifiers, text))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, key, modifiers, text))
        QApplication.processEvents()

    _held = []

    def text_field(node):
        """The name field in the head of node's visible settings panel: a plain, editable text field."""
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit):
                    if w.isVisible() and w.isEnabled() and not w.isReadOnly() and w.text() == label:
                        _held.append(panel)
                        return w
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        """Opens node's settings panel; showSelectedNodeSettingsPanel needs it to be the only selection."""
        gt.close_all_panels()
        QApplication.processEvents()
        host.clearSelection()
        host.selectNode(node, True)
        QApplication.processEvents()
        view = first_visible("NodeGraph")
        if view is not None:
            QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def steps():
        ok = yield ("until", lambda: first_visible("NodeGraph") is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the node graph is up")
        win = main_window()
        gt.require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active", "an inactive window drops shortcuts and graph clicks")

        # The viewer widget only exists once a Viewer node does.
        viewer = host.getNode("Viewer1") or host.createNode("Viewer")
        gt.require(viewer is not None, "create Viewer")
        ok = yield ("until", lambda: viewer_gl() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the viewer is up")
        source = host.createNode("Constant")
        gt.require(source is not None, "create Constant", gt.plugin_problem("Constant"))
        viewer.connectInput(0, source)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        graph = first_visible("NodeGraph")
        tab = first_visible("ViewerTab")
        gt.require(tab is not None, "the viewer tab is up")

        # ---- viewer keys with the pointer over the viewer and the click focus in the graph ------
        gt.section("viewer-keys")
        hover(graph)
        yield ("sleep", SETTLE_MS)
        QTest.mouseClick(graph.viewport(), Qt.LeftButton)
        yield ("sleep", SETTLE_MS)
        check(first_visible("NodeGraph").hasFocus() or graph.isAncestorOf(QApplication.focusWidget() or graph),
              "the click puts the focus in the node graph")
        gt.shot("m733-graph-clicked.png")

        hover(viewer_gl())
        yield ("sleep", SETTLE_MS)
        send_key(Qt.Key_F, text="f")
        yield ("sleep", SETTLE_MS)
        fitted = zoom_scale()
        check(fitted is not None and fitted > 0, "the viewer reports a zoom scale (got %r)" % fitted)
        send_key(Qt.Key_Plus, text="+")
        yield ("sleep", SETTLE_MS)
        zoomed = zoom_scale()
        check(fitted is not None and zoomed is not None and zoomed > fitted * (1 + SCALE_TOLERANCE),
              "the zoom-in key zooms the viewer with no click on it (%r -> %r)" % (fitted, zoomed))
        gt.shot("m733-viewer-zoomed.png")
        send_key(Qt.Key_F, text="f")
        yield ("sleep", SETTLE_MS)
        check(same_scale(zoom_scale(), fitted),
              "the fit key frames the image again (%r vs %r)" % (zoom_scale(), fitted))

        # ---- graph keys when the pointer comes back --------------------------------------------
        gt.section("graph-keys")
        disable = source.getParam("disableNode")
        gt.require(disable is not None, "the node has a disable parameter")
        disable.set(False)
        host.clearSelection()
        host.selectNode(source, False)
        hover(graph)
        yield ("sleep", SETTLE_MS)
        before = zoom_scale()
        send_key(Qt.Key_D, text="d")
        yield ("sleep", SETTLE_MS)
        check(disable.get() is True, "the disable key, over the graph, disables the selected node")
        check(same_scale(zoom_scale(), before), "the graph key leaves the viewer alone")
        gt.shot("m733-graph-disabled.png")
        send_key(Qt.Key_D, text="d")
        yield ("sleep", SETTLE_MS)
        check(disable.get() is False, "the same key enables it again")

        # ---- a field being edited keeps its keys -------------------------------------------------
        gt.section("text-field")
        blur = host.createNode("Blur")
        gt.require(blur is not None, "create Blur", gt.plugin_problem("Blur"))
        yield ("sleep", SETTLE_MS)
        open_panel(blur)
        field = None

        def field_up():
            nonlocal field
            field = text_field(blur)
            return field is not None

        ok = yield ("until", field_up, 10.0)
        gt.require(ok, "a text field of the properties panel is up")
        field.setFocus()
        field.clear()
        QApplication.processEvents()
        check(QApplication.focusWidget() is field, "the text field holds the focus")
        hover(viewer_gl())
        yield ("sleep", SETTLE_MS)
        check(QApplication.focusWidget() is field, "hovering the viewer leaves the text field its focus")
        before = zoom_scale()
        for ch, key in (("a", Qt.Key_A), ("f", Qt.Key_F), ("+", Qt.Key_Plus)):
            send_key(key, text=ch)
        yield ("sleep", SETTLE_MS)
        check(field.text() == "af+", "typing over the viewer lands in the field (got %r)" % field.text())
        check(same_scale(zoom_scale(), before), "the viewer's keys did not fire while typing")
        gt.shot("m733-typing-over-viewer.png")

        # ---- the pointer rules again once editing ends -------------------------------------------
        gt.section("after-editing")
        field.clearFocus()
        graph.setFocus()
        QApplication.processEvents()
        hover(graph)
        yield ("sleep", SETTLE_MS)
        hover(viewer_gl())
        yield ("sleep", SETTLE_MS)
        before = zoom_scale()
        send_key(Qt.Key_Plus, text="+")
        yield ("sleep", SETTLE_MS)
        after = zoom_scale()
        check(before is not None and after is not None and after > before * (1 + SCALE_TOLERANCE),
              "once editing ends the viewer takes its keys again (%r -> %r)" % (before, after))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
