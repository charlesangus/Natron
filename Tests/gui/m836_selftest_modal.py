"""A script that hangs on purpose in a modal QMessageBox, for Tests/gui/test-watchdog.sh to check what
run-gui-test.sh records about a hung run. It never passes: run-gui-test.sh's timeout ends it.

The dialog's exec() runs from a timer on the main thread and is never closed, so the main thread sits
in a nested event loop the way a real modal hang does. The watchdog is set only once the dialog is
scheduled, so the modal report cannot fire before the dialog is up.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

DIALOG_TEXT = "watchdog self-test: this dialog is never closed"
WATCHDOG_S = 600

try:
    import faulthandler

    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QMessageBox

    import guitest as gt
    from guitest import report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")

    def show_dialog():
        report("NOTE the dialog opens and is never closed")
        box = QMessageBox(QMessageBox.Icon.Warning, "Watchdog Self-Test", DIALOG_TEXT,
                          QMessageBox.StandardButton.Ok | QMessageBox.StandardButton.Cancel)
        box.exec()
        report("NOTE the dialog closed, which nothing in this script does")

    def steps():
        ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("NodeGraph")), 60.0)
        require(ok, "node graph widget is up")
        QTimer.singleShot(0, show_dialog)
        faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)
        yield ("until", lambda: False, 3600.0)

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
