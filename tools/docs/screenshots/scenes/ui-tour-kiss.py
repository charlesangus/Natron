"""Docs screenshot: a kiss previewed mid-drag in an enlarged Node Graph, the whole window.

A Constant, and a Blur being dragged by its body until its input arrow tips sit just under the
Constant, with Ctrl held, so the pipe the kiss would make is previewed in the Preferences'
Selection colour. The drag and Ctrl are left held for the grab.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ZOOM = 1.6
DRAG_STEPS = 6
# The input arrow tips stand about 25 scene units above the node, and a kiss reaches only 18
# viewport pixels, so this gap leaves the tips about 14 pixels under the Constant: close enough to
# kiss, far enough for the previewed pipe to show as more than a dot.
INPUT_GAP = 33.0
GRAPH_SHARE = 0.72

try:
    from PySide6.QtCore import QEvent, Qt

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def build(app):
        source = ds.create(app, "Constant", 0, 0)
        mover = ds.create(app, "Blur", 260, 260)
        other = ds.create(app, "Grade", -260, 0)
        app.clearSelection()
        graph = ds.root_graph()
        gt.require(graph is not None, "the node graph is visible")
        gt.require(ds.enlarge(graph, GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        ut.show_nodes(graph, [source, mover, other], ZOOM)
        yield ("sleep", ds.SETTLE_MS)

        start = ut.node_centre(mover)
        sx, sy = source.getPosition()[0:2]
        sw, sh = source.getSize()[0:2]
        end = (sx + sw / 2.0, sy + sh + INPUT_GAP + mover.getSize()[1] / 2.0)
        ut.graph_mouse(graph, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            pos = (start[0] + (end[0] - start[0]) * f, start[1] + (end[1] - start[1]) * f)
            ut.graph_mouse(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton)
        yield ("sleep", ds.SETTLE_MS)
        # Ctrl is seen by the held drag on its next move, so the pointer is nudged after the key.
        ut.graph_key(graph, QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier)
        ut.graph_mouse(graph, QEvent.MouseMove, (end[0] + 0.5, end[1]), Qt.NoButton, Qt.LeftButton, Qt.ControlModifier)
        ut.graph_mouse(graph, QEvent.MouseMove, end, Qt.NoButton, Qt.LeftButton, Qt.ControlModifier)
        yield ("sleep", ds.SETTLE_MS)
        gt.require(mover.getInput(0) is None, "the preview alone connects nothing")

    ds.run(app, build)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
