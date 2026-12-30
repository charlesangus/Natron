"""Docs screenshot: a particle fountain in the 3D view and its solver block in the Node Graph, the whole window.

An empty point stream into a particle solver block made by createLoopPair: a ParticleSolverBegin,
a ParticleEmit whose Source is a raised GeoPrimitive grid, a GeoKernel adding gravity, and a
ParticleSolverEnd, then GeoToUSD into the Viewer. The timeline is played from frame 1 to
LAST_FRAME, since each frame is solved from the one before, and the 3D view is framed on the
particles. The Node Graph moves to the full-height pane on the right, since the strip a 3D view
leaves under it is too short for the solver block at a readable size.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

LAST_FRAME = 24
BIRTH_RATE = 2000.0
LIFE = 1.2
LIFE_VARIANCE = 0.2
INITIAL_VELOCITY = (0.0, 6.0, 0.0)
VELOCITY_VARIANCE = (1.5, 1.5, 1.5)
GRID_HEIGHT = 0.5
GRAVITY = "v@force = {0, -9.8, 0}; f@pscale = 0.04;"
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
ROW = 100
NODE_GRAPH_TAB = "nodeGraph"
LABEL = 160
VIEWER_SHARE = 0.85

try:
    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    def build(app):
        app.getProjectParam("frameRange").set(1, LAST_FRAME)
        grid = ds.create(app, "GeoPrimitive", 400, 0)
        ds.param(grid, "type").setValue(SHAPE_GRID)
        raised = ds.create(app, "GeoTransform", 400, ROW)
        ds.connect(raised, 0, grid)
        ds.param(raised, "translate").set(0.0, GRID_HEIGHT, 0.0)

        # The solver block needs a stream to start from, and an emitter adds every particle.
        empty = ds.create(app, "GeoPrimitive", 0, 0)
        ds.param(empty, "type").setValue(SHAPE_CUBE)
        clear = ds.create(app, "GeoKernel", 0, ROW)
        ds.connect(clear, 0, empty)
        ds.param(clear, "runOver").setValue(RUN_OVER_POINTS)
        ds.param(clear, "snippet").setValue(EMPTY_STREAM)

        pair = app.createLoopPair("ParticleSolver", None, raised)
        gt.require(len(pair) == 3, "createLoopPair returns the begin, the end and the emitter")
        begin, end, emit = pair
        begin.setPosition(0, 2 * ROW)
        emit.setPosition(0, 3 * ROW)
        end.setPosition(0, 5 * ROW)
        ds.connect(begin, 0, clear)
        ds.param(emit, "birthRate").setValue(BIRTH_RATE)
        ds.param(emit, "life").setValue(LIFE)
        ds.param(emit, "lifeVariance").setValue(LIFE_VARIANCE)
        ds.param(emit, "initialVelocity").set(*INITIAL_VELOCITY)
        ds.param(emit, "velocityVariance").set(*VELOCITY_VARIANCE)
        gravity = ds.create(app, "GeoKernel", 0, 4 * ROW)
        ds.connect(gravity, 0, emit)
        ds.param(gravity, "runOver").setValue(RUN_OVER_POINTS)
        ds.param(gravity, "snippet").setValue(GRAVITY)
        end.disconnectInput(0)
        ds.connect(end, 0, gravity)
        to_usd = ds.create(app, "GeoToUSD", 0, 6 * ROW)
        ds.connect(to_usd, 0, end)
        viewer = ds.viewer(app, to_usd)
        viewer.setPosition(0, 7 * ROW)
        app.clearSelection()
        ds.fit_graph(app)

        ok = yield ("until", lambda: ut.scene_view() is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the Viewer shows the 3D view")
        yield from ut.play_to(app, LAST_FRAME)
        yield from ut.dock_in_right_pane(app, [NODE_GRAPH_TAB], ds.root_graph)
        gt.require(ds.enlarge(ut.scene_view(), VIEWER_SHARE), "the Viewer pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        yield from ut.show_scene()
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
