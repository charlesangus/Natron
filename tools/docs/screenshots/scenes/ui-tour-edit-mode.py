"""Docs screenshot: Edit Mode on a Grade's Gain, mid-stroke over the Viewer, the whole window.

A soft grey Ramp through a Grade into the Viewer, the Grade panel open. A plain gradient rather
than a colour wheel keeps the trackball disc readable against what is behind it. Edit Mode is
engaged from the Gain row's Edit Mode button and set to C; a press over the Viewer and a drag up
and to the right are left held, so with the default Edit Mode Feedback (Crosshair + reveal) the
trackball disc and the hint block show at the press point, and the knob's row carries the engaged
outline. The reveal is its own top-level window, so the grab paints it over the screen grab. The
Viewer pane is made taller and the press made high in it, so the hint block hanging under the
disc stays inside the Viewer instead of over the timeline.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

KNOB = "gain"
ROW = 130
DRAG_STEP = (9, -6)
RAMP_DARK = (0.12, 0.12, 0.13, 1.0)
RAMP_LIGHT = (0.42, 0.42, 0.44, 1.0)
VIEWER_SHARE = 0.75
# The disc's top reaches about 140 px above the press; the hint block hangs about 320 px below it.
PRESS_FROM_TOP_PX = 165
REACH_BELOW_PX = 330

try:
    from PySide6.QtCore import QPoint, Qt

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def high_in_the_viewer(gl):
        return gl.mapToGlobal(QPoint(gl.width() // 2, PRESS_FROM_TOP_PX))

    def build(app):
        ramp = ds.create(app, "Ramp", 0, 0)
        ds.set_values(ramp, "color0", *RAMP_DARK)
        ds.set_values(ramp, "color1", *RAMP_LIGHT)
        ds.set_values(ramp, "point0", 0.0, 540.0)
        ds.set_values(ramp, "point1", 1920.0, 540.0)
        grade = ds.create(app, "Grade", 0, ROW, panel=True)
        ds.connect(grade, 0, ramp)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 2 * ROW)
        gl = ut.viewer_gl()
        gt.require(gl is not None and ds.enlarge(gl, VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()
        gt.require(ut.viewer_gl().height() >= PRESS_FROM_TOP_PX + REACH_BELOW_PX,
                   "the Viewer is tall enough for the disc and hint block", "%d px" % ut.viewer_gl().height())
        yield from ut.edit_mode_stroke(KNOB, Qt.Key_C, high_in_the_viewer, DRAG_STEP)

    ds.run(app, build, overlays=ds.floating_windows)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
