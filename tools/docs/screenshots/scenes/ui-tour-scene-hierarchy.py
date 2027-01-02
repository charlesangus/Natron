"""Docs screenshot: a USD graph and the scene it builds in the Viewer's 3D view, the whole window.

A USDCube named Box and a USDSphere named Ball, each under a USDXformPrim (Left, Right) that moves
it aside, merged by a USDMerge into the Viewer. The prims take the nodes' names, so the stage holds
/Left/Box and /Right/Ball and the 3D view draws the two shapes apart. The Node Graph moves to the full-height pane on the right, since the
graph is the subject and the strip a 3D view leaves under it is too short to read it.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

NODE_GRAPH_TAB = "nodeGraph"
VIEWER_SHARE = 0.85

try:
    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def build(app):
        ut.transformed_pair(app)
        ds.fit_graph(app)
        yield from ut.show_scene()
        yield from ut.dock_in_right_pane(app, [NODE_GRAPH_TAB], ds.root_graph)
        gt.require(ds.enlarge(ut.scene_view(), VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        yield from ut.show_scene()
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
