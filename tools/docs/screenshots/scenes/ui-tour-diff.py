"""Docs screenshot: the Node Graph comparing the open project with a saved copy, the whole window.

A CheckerBoard -> Blur -> Sharpen -> Grade chain is saved as the base. Then the Blur's size is
raised, the Sharpen is deleted and the gap closed, and a Glow is added. Compare with File against
the base tints the Glow as added and the Blur and Grade as changed, draws a ghost where the Sharpen
was and shows the merge bar; the Blur's change popover is opened, listing its size as Ours and
Theirs with the buttons to keep either.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ROW = 120
COLUMN = 260
BASE_SIZE = 3.0
EDITED_SIZE = 8.0
GRAPH_SHARE = 0.72

try:
    import _docshot as ds
    import guitest as gt

    def build(app):
        checker = ds.create(app, "CheckerBoard", 0, 0)
        blur = ds.create(app, "Blur", 0, ROW)
        ds.connect(blur, 0, checker)
        ds.param(blur, "size").set(BASE_SIZE, BASE_SIZE)
        sharpen = ds.create(app, "Sharpen", 0, 2 * ROW)
        ds.connect(sharpen, 0, blur)
        grade = ds.create(app, "Grade", 0, 3 * ROW)
        ds.connect(grade, 0, sharpen)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 4 * ROW)
        base = os.path.join(gt.OUT, "ui-tour-diff-base.ntpz")
        gt.require(app.saveProjectAs(base), "save the base project")

        ds.param(blur, "size").set(EDITED_SIZE, EDITED_SIZE)
        sharpen.destroy(False)
        yield ("sleep", ds.SETTLE_MS)
        ds.connect(grade, 0, blur)
        glow = ds.create(app, "Glow", COLUMN, 3 * ROW)
        ds.connect(glow, 0, blur)
        yield ("sleep", ds.SETTLE_MS)

        gt.require(ds.enlarge(ds.root_graph(), GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        ds.fit_graph(app)
        gt.require(app.compareWithFile(base), "compare with the base project")
        ok = yield ("until", lambda: app.getDiffGhostCount() > 0, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the comparison draws the deleted node's ghost")
        ok = yield ("until", lambda: str(app.mergeBarMode()) == "comparison", ds.POLL_TIMEOUT_S)
        gt.require(ok, "the merge bar shows the comparison")
        ds.fit_graph(app)
        gt.require(app.openMergePopover(blur), "open the Blur's change popover")
        ok = yield ("until", lambda: len(app.getMergePopoverRows()) > 0, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the popover lists the Blur's changes")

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
