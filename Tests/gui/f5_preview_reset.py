"""A project reset after a file dialog has shown its preview viewer, and a reset while the dialog is
open, followed by a project format change: Natron survives both, and the open dialog's preview
comes back when it is toggled on again.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/f5-preview-reset/out GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/f5_preview_reset.py build/fast/App/Natron'

app.getSequenceDialog() is parented to the main window rather than to a node's settings panel, so
the reset cannot destroy the dialog under its own modal loop.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0

try:
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import OUT, check, finish, report, require, run

    folder = os.path.join(OUT, "f5-preview-reset")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for frame in range(1, 4):
        path = os.path.join(folder, "plate.%04d.exr" % frame)
        if not os.path.exists(path):
            open(path, "w").close()

    opened = {}

    def open_dialog():
        # The dialog runs its own modal loop, so it is raised from a timer.
        opened["returned"] = False

        def go():
            try:
                app.getSequenceDialog(["exr"], folder)
            finally:
                opened["returned"] = True

        QTimer.singleShot(0, go)

    def modal_dialog():
        w = QApplication.activeModalWidget()
        return w if w is not None and gt.class_name(w) == "SequenceFileDialog" else None

    def toggle_button(dialog):
        return dialog.findChild(QWidget, "SequenceFileDialogTogglePreviewButton")

    def visible_preview(dialog):
        for w in dialog.findChildren(QWidget):
            try:
                if gt.class_name(w) == "ViewerTab" and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def change_project_format(label):
        fmt = app.getProjectParam("outputFormat")
        require(fmt is not None, "the project has an outputFormat parameter")
        before = fmt.getValue()
        fmt.setValue(1 if before == 0 else 0)
        check(fmt.getValue() != before, "%s: the project format changes (%d -> %d)" % (label, before, fmt.getValue()))

    def reset_project(label):
        # A project with nodes that is not saved asks whether to save it, modally, before a reset.
        require(app.saveProjectAs(os.path.join(folder, "%s.ntpz" % label)), "%s: save, so the reset does not ask to save" % label)
        require(app.resetProject(), "%s: reset the project" % label)

    def close(dialog):
        dialog.reject()
        return ("until", lambda: opened.get("returned", False), POLL_TIMEOUT_S)

    def steps():
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")

        gt.section("reset after the dialog closed")
        open_dialog()
        ok = yield ("until", lambda: modal_dialog() is not None, POLL_TIMEOUT_S)
        require(ok, "the sequence dialog opens")
        dialog = modal_dialog()
        button = toggle_button(dialog)
        require(button is not None, "the dialog has a preview toggle")
        check(button.isEnabled(), "the preview toggle is enabled, so the preview viewer exists")
        ok = yield close(dialog)
        require(ok, "the dialog closes")
        reset_project("after-close")
        yield ("sleep", SETTLE_MS)
        change_project_format("after the reset")
        yield ("sleep", SETTLE_MS)
        check(app.createNode("Constant") is not None, "Natron still creates nodes")

        gt.section("reset while the dialog is open")
        open_dialog()
        ok = yield ("until", lambda: modal_dialog() is not None, POLL_TIMEOUT_S)
        require(ok, "the sequence dialog opens again")
        dialog = modal_dialog()
        button = toggle_button(dialog)
        require(button is not None, "the reopened dialog has a preview toggle")
        button.click()
        ok = yield ("until", lambda: visible_preview(dialog) is not None, POLL_TIMEOUT_S)
        check(ok, "the preview shows before the reset")
        reset_project("dialog-open")
        yield ("sleep", SETTLE_MS)
        change_project_format("with the dialog open")
        yield ("sleep", SETTLE_MS)
        require(modal_dialog() is dialog, "the dialog is still open after the reset")
        check(visible_preview(dialog) is None, "the reset removed the destroyed preview viewer")
        if button.isChecked():
            button.click()
        button.click()
        ok = yield ("until", lambda: visible_preview(dialog) is not None, POLL_TIMEOUT_S)
        check(ok, "toggling the preview on recreates the preview viewer")
        gt.shot("f5-preview-reset-dialog.png")
        ok = yield close(dialog)
        require(ok, "the dialog closes after the reset")
        change_project_format("after the dialog closed")
        yield ("sleep", SETTLE_MS)
        report("NOTE Natron survived both resets")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
