"""Docs screenshot: the two node styles side by side in an enlarged Node Graph, the whole window.

On the left an image chain in the default Classic style, CheckerBoard -> Grade -> Blur; on the
right a USD chain in the default Flow style, a USDCube and a USDSphere each under a USDXformPrim
and both into a USDMerge. The Viewer is put back on the Blur: the 3D view's minimum height would
keep the Node Graph from growing. The preferences are left at their defaults, so the shot shows
what a fresh install draws.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ROW = 120
COLUMN = 220
USD_X = 600
GRAPH_SHARE = 0.72

try:
    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def build(app):
        checker = ds.create(app, "CheckerBoard", 0, 0)
        grade = ds.create(app, "Grade", 0, ROW)
        ds.connect(grade, 0, checker)
        blur = ds.create(app, "Blur", 0, 2 * ROW)
        ds.connect(blur, 0, grade)

        ut.transformed_pair(app, USD_X, ROW, COLUMN)
        # The pair leaves the Viewer on its merge, and connectInput refuses an occupied input.
        app.getNode("Viewer1").disconnectInput(0)
        viewer = ds.viewer(app, blur)
        viewer.setPosition(0, 3 * ROW)
        gt.require(ds.enlarge(ds.root_graph(), GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")
        yield from ds.wait_for_viewer()
        ds.fit_graph(app)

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
