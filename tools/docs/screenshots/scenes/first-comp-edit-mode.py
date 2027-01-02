"""Docs screenshot: Edit Mode on the first comp's Grade Gain, mid-stroke over the Viewer, the whole window.

The step 2 graph (see _firstcomp.py) with the Grade panel open. Edit Mode is engaged from the Gain
row's Edit Mode button and set to T. The Viewer pane is made taller and the image is zoomed out so
it ends well right of the press, which is made near the Viewer's left edge: the temperature and
tint disc, its labels and the hint block under it then sit wholly inside the Viewer, over plain
background beside the colour wheel. A drag is left held, so with the default Edit Mode Feedback
(Crosshair + reveal) the disc and the hint block show at the press point. The reveal is its own
top-level window, so the grab paints it over the screen grab.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

KNOB = "gain"
DRAG_STEP = (9, -4)
VIEWER_SHARE = 0.75
FORMAT_WIDTH = 1924
# The disc with its side labels reaches about 175 px either side of the press and its top label
# about 140 px above it; the hint block hangs about 320 px below it.
PRESS_FROM_LEFT_PX = 215
PRESS_FROM_TOP_PX = 165
DISC_REACH_PX = 175
REACH_BELOW_PX = 330
IMAGE_GAP_PX = 40

try:
    from PySide6.QtCore import Q_ARG, QMetaObject, QPoint, Qt
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import _firstcomp
    import _uitour as ut
    import guitest as gt

    def beside_the_wheel(gl):
        return gl.mapToGlobal(QPoint(PRESS_FROM_LEFT_PX, PRESS_FROM_TOP_PX))

    def centre_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible() and tab.metaObject().indexOfMethod("centerViewer()") >= 0:
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    QApplication.processEvents()
                    return True
            except RuntimeError:
                continue
        return False

    def stroke(app):
        gl = ut.viewer_gl()
        gt.require(gl is not None, "the viewer is visible")
        gt.require(ds.enlarge(gl, VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        yield ("sleep", ut.STEP_MS)
        gl = ut.viewer_gl()
        gt.require(gl.height() >= PRESS_FROM_TOP_PX + REACH_BELOW_PX,
                   "the Viewer is tall enough for the disc and hint block", "%d px" % gl.height())
        gt.require(centre_viewer(), "the Viewer has a centerViewer slot")
        image_width = gl.width() - 2 * (PRESS_FROM_LEFT_PX + DISC_REACH_PX + IMAGE_GAP_PX)
        gt.require(image_width > 0, "the Viewer is wide enough to keep the image clear of the disc",
                   "%d px" % gl.width())
        QMetaObject.invokeMethod(gl, "zoomSlot", Q_ARG(int, max(1, int(100.0 * image_width / FORMAT_WIDTH))))
        QApplication.processEvents()
        yield from ds.wait_for_viewer()
        yield from ut.edit_mode_stroke(KNOB, Qt.Key_T, beside_the_wheel, DRAG_STEP)

    ds.run(app, _firstcomp.build(2, finish=stroke), overlays=ds.floating_windows)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
