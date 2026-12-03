"""A node deleted, or the project reset, while one of its file parameters' dialogs is open (as a
live-session op or resync reload does): the dialog closes by itself and Natron survives.

Each case opens a node's settings panel, clicks a file parameter's open-file button (which runs
the dialog modally), then, from inside that modal loop, deletes the node or resets the project:
  - read-deleted: a Read's file dialog, then the Read is destroyed;
  - read-reset: a Read's file dialog, then the project is reset;
  - write-deleted: a Write's save dialog, then the Write is destroyed.
After each, the dialog must have closed without being touched, the button's slot must have
returned, and Natron must still create nodes.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/f5-knob-dialog/out GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/f5_knob_dialog_node_deleted.py build/fast/App/Natron'
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0

try:
    from PySide6.QtCore import QMetaObject, QTimer
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QPushButton

    import guitest as gt
    from guitest import OUT, check, finish, report, require, run

    folder = os.path.join(OUT, "f5-knob-dialog")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for frame in range(1, 4):
        path = os.path.join(folder, "plate.%04d.exr" % frame)
        if not os.path.exists(path):
            open(path, "w").close()

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def file_button(panel):
        if panel is None:
            return None
        for w in panel.findChildren(QPushButton):
            try:
                if w.objectName().endswith("OpenFileButton") and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def modal_dialog():
        w = QApplication.activeModalWidget()
        return w if w is not None and gt.class_name(w) == "SequenceFileDialog" else None

    opened = {}

    def click_later(button):
        # The button's slot runs the dialog's modal loop, so it is clicked from a timer.
        opened["returned"] = False

        def go():
            try:
                button.click()
            finally:
                opened["returned"] = True

        QTimer.singleShot(0, go)

    def open_panel(node):
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(node_graph_view(), "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: file_button(panel_of(node)) is not None, POLL_TIMEOUT_S)
        return ok

    def open_file_dialog(label, node):
        ok = yield from open_panel(node)
        require(ok, "%s: the settings panel shows an open-file button" % label)
        click_later(file_button(panel_of(node)))
        ok = yield ("until", lambda: modal_dialog() is not None, POLL_TIMEOUT_S)
        require(ok, "%s: the open-file button opens a sequence dialog" % label)

    def expect_closed(label):
        ok = yield ("until", lambda: opened.get("returned", False) and modal_dialog() is None, POLL_TIMEOUT_S)
        if not ok:
            dialog = modal_dialog()
            if dialog is not None:
                dialog.reject()
                yield ("until", lambda: opened.get("returned", False), POLL_TIMEOUT_S)
        check(ok, "%s: the dialog closed by itself and the button's slot returned" % label)
        yield ("sleep", SETTLE_MS)
        probe = app.createNode("Constant")
        check(probe is not None, "%s: Natron still creates nodes" % label)
        if probe is not None:
            probe.destroy()
        yield ("sleep", SETTLE_MS)

    def steps():
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        plate = os.path.join(folder, "plate.####.exr")

        gt.section("read-deleted")
        read = app.createReader(plate)
        require(read is not None, "read-deleted: create a Read")
        yield from open_file_dialog("read-deleted", read)
        read.destroy()
        yield from expect_closed("read-deleted")

        gt.section("read-reset")
        read = app.createReader(plate)
        require(read is not None, "read-reset: create a Read")
        yield from open_file_dialog("read-reset", read)
        # A project with nodes that is not saved asks whether to save it, modally, before a reset.
        require(app.saveProjectAs(os.path.join(folder, "read-reset.ntpz")), "read-reset: save, so the reset does not ask to save")
        require(app.resetProject(), "read-reset: reset the project with the dialog open")
        yield from expect_closed("read-reset")

        gt.section("write-deleted")
        write = app.createWriter(os.path.join(folder, "out.####.exr"))
        require(write is not None, "write-deleted: create a Write")
        yield from open_file_dialog("write-deleted", write)
        write.destroy()
        yield from expect_closed("write-deleted")

        report("NOTE Natron survived every deletion under an open file dialog")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
