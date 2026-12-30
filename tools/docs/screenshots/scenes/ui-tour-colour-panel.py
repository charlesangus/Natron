"""Docs screenshot: the colour adjustment panel of a Grade's Gain, cropped to the Grade panel.

A ColorWheel through a Grade into the Viewer, the Grade panel open with Gain warmed a little and
its adjustment panel (the trackball wheel with the Hue, Sat, Value, Temp and Tint sliders) opened
from the row's panel button.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

KNOB = "gain"
GAIN = (1.15, 1.0, 0.85, 1.0)
ROW = 130

try:
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def adjust_panel_shown():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "ColorAdjustPanel" and w.isVisible():
                    return True
            except RuntimeError:
                continue
        return False

    def build(app):
        wheel = ds.create(app, "ColorWheel", 0, 0)
        grade = ds.create(app, "Grade", 0, ROW, panel=True)
        ds.connect(grade, 0, wheel)
        ds.set_values(grade, KNOB, *GAIN)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 2 * ROW)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()

        ok = yield ("until", lambda: ut.colour_knob_row(KNOB) is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Grade panel shows the %s row" % KNOB)
        button = ut.row_button(ut.colour_knob_row(KNOB), "ColorSelectorButton")
        gt.require(button is not None and button.isCheckable(), "the %s row has a panel button" % KNOB)
        if not button.isChecked():
            button.click()
        ok = yield ("until", adjust_panel_shown, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the panel button opens the colour adjustment panel")
        ok = yield ("until", lambda: ds.panel_region() is not None and not ds.panel_region().isEmpty(), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Grade panel is on screen")

    ds.run(app, build, ds.panel_region)
except Exception:
    import traceback
    sys.stderr.write(traceback.format_exc())
    sys.stderr.flush()
    os._exit(1)
