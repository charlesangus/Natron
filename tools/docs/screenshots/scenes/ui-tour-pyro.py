"""Docs screenshot: the Fire toolset's network in the Node Graph and its plume in the 3D view, the whole window.

The Fire toolset is run as the node graph's creation runs it, with nothing selected, so it builds
its emitter sphere, PyroSource, VolumeRasterizeAttributes, PyroSolver with its microsolvers on the
Forces input, GeoFileCache, GeoToUSD and a USDAssignMaterial with a USDVolumeMaterial. The solver
is switched to the CPU, which needs no GPU device, and the Viewer is put on the USDAssignMaterial at
SHOT_FRAME, so the 3D view draws the volume.

The network is a tall chain that the Node Graph's usual strip under the viewer can only show
unreadably small, so the Node Graph is moved into the full-height pane on the right, and the 3D
view is dollied in from the scene's framing, which takes in the whole simulation domain.
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

TOOLSET = "PyroFireToolset"
SHOT_FRAME = 16
USE_GPU_OFF = 2
SOLVE_TIMEOUT_S = 220.0
NODE_GRAPH_TAB = "nodeGraph"
COLUMN_SLACK = 40
COLUMN_GAP = 160
LABEL = 190
VIEWER_SHARE = 0.85
DOLLY_NOTCHES = 4

try:
    import NatronGui

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def only(app, plugin_id):
        found = [n for n in app.getChildren() if n.getPluginID() == plugin_id]
        gt.require(len(found) == 1, "the toolset builds one %s (got %d)" % (plugin_id, len(found)))
        return found[0]

    def spread_columns(app):
        """The toolset sets its side column one node width over, under the main chain's names."""
        nodes = app.getChildren()
        left = min(n.getPosition()[0] for n in nodes)
        for n in nodes:
            x, y = n.getPosition()[0:2]
            if x > left + COLUMN_SLACK:
                n.setPosition(x + COLUMN_GAP, y)

    def build(app):
        gt.require(TOOLSET in NatronGui.natron.getPluginIDs(), "the %s toolset is registered" % TOOLSET,
                   gt.plugin_problem(TOOLSET))
        app.getProjectParam("frameRange").set(1, SHOT_FRAME)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        gt.require(viewer is not None, "a Viewer exists")
        gui_app = NatronGui.natron.getGuiInstance(0)
        gui_app.clearSelection()
        gui_app.createNodeInGraph(TOOLSET)
        gt.close_all_panels()
        gui_app.clearSelection()
        ds.param(only(app, "PyroSolver"), "useGpu").setValue(USE_GPU_OFF)
        assign = only(app, "USDAssignMaterial")
        x, y = assign.getPosition()[0:2]
        viewer.setPosition(x, y + 150)
        viewer.disconnectInput(0)
        ds.connect(viewer, 0, assign)
        spread_columns(app)
        ds.fit_graph(app)

        ok = yield ("until", lambda: ut.scene_view() is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Viewer shows the 3D view")
        asked_ms = int(time.time() * 1000)
        app.getViewer(viewer.getScriptName()).seek(SHOT_FRAME)

        def solved():
            v = ut.scene_view()
            return (app.timelineGetTime() == SHOT_FRAME and v is not None
                    and (v.property("natronSceneSyncedAtMs") or 0) >= asked_ms and ut.scene_drawn())
        ok = yield ("until", solved, SOLVE_TIMEOUT_S)
        gt.require(ok, "the 3D view shows frame %d (%r)" % (SHOT_FRAME, ut.scene_error()))
        yield from ut.dock_in_right_pane(app, [NODE_GRAPH_TAB], ds.root_graph)
        gt.require(ds.enlarge(ut.scene_view(), VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        yield from ut.show_scene()
        ds.wheel(ut.scene_view(), DOLLY_NOTCHES)
        ok = yield ("until", ut.scene_drawn, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view redraws dollied in (%r)" % (ut.scene_error(),))
        app.clearSelection()
        ut.fit_nodes(ds.root_graph(), app.getChildren(), label=LABEL)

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
