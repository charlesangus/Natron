"""Docs screenshot: Edit Mode on a Grade's Gain, mid-stroke over the Viewer, the whole window.

A ColorWheel through a Grade into the Viewer, the Grade panel open. Edit Mode is engaged from the
Gain row's Edit Mode button and set to C; a press over the Viewer and a drag up and to the right
are left held, so with the default Edit Mode Feedback (Crosshair + reveal) the trackball disc and
the hint block show at the press point, and the knob's row carries the engaged outline. The reveal
is its own top-level window, so the grab paints it over the screen grab.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

KNOB = "gain"
ROW = 130
STEP_MS = 300
DRAG_STEPS = 8
DRAG_STEP = (9, -6)

try:
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtGui import QCursor
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    _held = []

    def engaged():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "ColorEditModeButton" and w.isChecked():
                    return True
            except RuntimeError:
                continue
        return False

    def viewer_gl():
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if visible:
            _held.append(visible[0])
            return visible[0]
        return None

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        grade = ds.create(app, "Grade", 0, ROW, panel=True)
        ds.connect(grade, 0, wheel)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 2 * ROW)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()

        ok = yield ("until", lambda: ut.colour_knob_row(KNOB) is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Grade panel shows the %s row" % KNOB)
        button = ut.row_button(ut.colour_knob_row(KNOB), "ColorEditModeButton")
        gt.require(button is not None, "the %s row has an Edit Mode button" % KNOB)
        button.click()
        ok = yield ("until", engaged, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Edit Mode button engages Edit Mode on %s" % KNOB)
        ut.send_key(Qt.Key_C)
        yield ("sleep", STEP_MS)

        gl = viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        start = ut.widget_centre(gl)
        QCursor.setPos(start)
        yield ("sleep", STEP_MS)
        ut.press(start)
        yield ("sleep", STEP_MS)
        for k in range(1, DRAG_STEPS + 1):
            ut.drag_to(QPoint(start.x() + DRAG_STEP[0] * k, start.y() + DRAG_STEP[1] * k))
        ok = yield ("until", lambda: len(ds.floating_windows()) > 0, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the trackball disc shows during the stroke")
        yield from ds.wait_for_viewer()

    ds.run(app, build, overlays=ds.floating_windows)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
