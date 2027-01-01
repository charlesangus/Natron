"""A Roto shape's points animate a second shape through a Curve Network, at 1920x1080.

Builds Roto1 with a white square whose translate is keyed to slide right, and Roto2 (reading Roto1)
with a red square keyed in place. A CurveNetwork reads Roto1's square with Shape (points only, in
transformed space), delays its curves by DELAY frames with Shift, and exports them In Order onto
Roto2.<square>.points. At three frames each point of the red square sits where the white square's
point was DELAY frames before. Turning the export's Active off gives the red square its keys back:
its key times and its points at every frame are what they were before the export.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_shape_export.py <Natron binary>

Shots: curve_shape_export_driven.png (the viewer at frame CHECK_FRAMES[1]: the red square trails
the white one by DELAY frames along its path) and curve_shape_export_off.png (the same frame with
the export off: the red square back at its keyed place, below the white one's path).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 300
RENDER_MS = 1500
FPS = 24.0
FIRST, LAST = 1, 10
T = 1.0
LEAD_X, LEAD_Y, SIZE = 200.0, 600.0, 200.0
FOLLOW_X, FOLLOW_Y = 1400.0, 350.0
TRAVEL = 1200.0
DELAY = 2
CHECK_FRAMES = (4, 7, 10)
TOL = 1e-3
MATCH_IN_ORDER = 1
SPACE_TRANSFORMED = 1
UNITS_FRAMES = 1

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    _keep = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        viewer = None
        follow_roto = None
        network = None
        lead = None
        follow = None
        export = None
        keys = None
        stored = None

    S = Session()

    def point(shape, index, frame):
        found = shape.getControlPointPosition(index, float(frame))
        return float(found[0]), float(found[1])

    def points(shape, frame):
        return [point(shape, i, frame) for i in range(shape.getNumControlPoints())]

    def key_times(shape):
        return tuple(sorted(float(t) for t in shape.getKeyframes()))

    def follow_all():
        return {f: points(S.follow, f) for f in range(FIRST, LAST + 1)}

    def expected(frame):
        translate = S.lead.getParam("translate")
        dx = translate.getValueAtTime(float(frame - DELAY), 0)
        dy = translate.getValueAtTime(float(frame - DELAY), 1)
        return [(x + dx, y + dy) for x, y in points(S.lead, T)]

    def misses(frame):
        got = points(S.follow, frame)
        want = expected(frame)
        return [(i, got[i], want[i]) for i in range(len(want))
                if abs(got[i][0] - want[i][0]) > TOL or abs(got[i][1] - want[i][1]) > TOL]

    def following():
        return all(not misses(f) for f in CHECK_FRAMES)

    def make_roto(x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        roto = app.createNode("Roto", -1, None, props)
        require(roto is not None, "created a Roto", gt.plugin_problem("Roto"))
        roto.setPosition(x, y)
        # A Roto writes only alpha by default, which the viewer's RGB display shows as black.
        layer = roto.getParam("layer")
        require(layer is not None, "%s has a layer selector" % roto.getScriptName())
        layer.setChannels(["R", "G", "B", "A"])
        context = roto.getRotoContext()
        require(context is not None, "%s has curves" % roto.getScriptName())
        _keep[roto.getScriptName()] = (roto, context)
        return roto, context

    def seek(frame):
        py_viewer = _keep.get("py_viewer")
        if py_viewer is None:
            py_viewer = app.getViewer(S.viewer.getScriptName())
            _keep["py_viewer"] = py_viewer
        py_viewer.seek(frame)

    def state_build():
        gt.section("build")
        lead_roto, lead_context = make_roto(0, 0)
        follow_roto, follow_context = make_roto(0, 150)
        S.follow_roto = follow_roto
        S.lead = lead_context.createRectangle(LEAD_X, LEAD_Y, SIZE, T)
        S.follow = follow_context.createRectangle(FOLLOW_X, FOLLOW_Y, SIZE, T)
        require(S.lead is not None and S.follow is not None, "created the two squares")
        _keep["shapes"] = (S.lead, S.follow)
        translate = S.lead.getParam("translate")
        require(translate is not None, "the white square has a translate parameter")
        translate.setValueAtTime(0.0, float(FIRST), 0)
        translate.setValueAtTime(TRAVEL, float(LAST), 0)
        colour = S.follow.getParam("color")
        if colour is not None:
            colour.set(1.0, 0.1, 0.1, 1.0)
        S.keys = key_times(S.follow)
        S.stored = follow_all()
        report("NOTE the red square's keys are at %r" % (S.keys,))

        check(follow_roto.connectInput(0, lead_roto), "%s reads %s" % (follow_roto.getScriptName(), lead_roto.getScriptName()))
        S.viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(S.viewer is not None, "a Viewer node exists")
        if S.viewer.getInput(0) is not None:
            S.viewer.disconnectInput(0)
        check(S.viewer.connectInput(0, follow_roto), "the Viewer shows %s" % follow_roto.getScriptName())

        network = sgu.create(app, "CurveNetwork", 300, 0)
        S.network = network
        shape = sgu.create(app, "curve_Shape", 0, -300, network)
        shift = sgu.create(app, "curve_Shift", 0, -200, network)
        S.export = sgu.create(app, "curve_Export", 0, -100, network)
        _keep["network"] = (network, shape, shift, S.export)
        shape.getParam("source").setValue(lead_roto.getScriptName())
        shape.getParam("shapes").setValue(S.lead.getScriptName())
        shape.getParam("space").setValue(SPACE_TRANSFORMED)
        shift.getParam("units").setValue(UNITS_FRAMES)
        shift.getParam("scrollOffset").setValue(float(DELAY))
        check(cp.connect(shape, shift, "in"), "Shift reads Shape")
        check(cp.connect(shift, S.export, "in"), "Export reads Shift")
        S.export.getParam("match").setValue(MATCH_IN_ORDER)
        S.export.getParam("targets").setValue("%s.%s.points" % (follow_roto.getScriptName(), S.follow.getScriptName()))

        ok = yield ("until", following, cp.WAIT_S)
        for frame in CHECK_FRAMES:
            check(not misses(frame), "frame %d: each red point sits where the white one was %d frames before (%r)"
                  % (frame, DELAY, misses(frame)))
        require(ok, "the export moves the red square")
        for node in (shape, shift, S.export):
            check(not gt.node_error(node), "%s has no error (%r)" % (node.getScriptName(), gt.node_error(node)))

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            try:
                if tab.isVisible():
                    QMetaObject.invokeMethod(tab, "centerViewer")
                    break
            except RuntimeError:
                continue
        QApplication.processEvents()

    def state_driven_shot():
        gt.section("driven shot")
        ok = yield ("until", gt.viewer_up, cp.WAIT_S)
        require(ok, "the viewer is up")
        root = sgu.show_root_graph(app)
        require(root is not None, "the main graph is showing")
        # The open panel makes Roto2's viewer interact draw the red square's outline and points.
        app.selectNode(S.follow_roto, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(root, "showSelectedNodeSettingsPanel", Qt.DirectConnection)
        ok = yield from gt.wait_viewer_interface(S.follow_roto)
        require(ok, "Roto2's viewer interface is up")
        check(sgu.open_graph(app, S.network), "the curve network's graph is showing")
        seek(CHECK_FRAMES[1])
        yield ("until", lambda: app.timelineGetTime() == CHECK_FRAMES[1], cp.WAIT_S)
        fit_viewer()
        yield ("sleep", RENDER_MS)
        gt.shot("curve_shape_export_driven.png")

    def state_off():
        gt.section("export off")
        S.export.getParam("active").setValue(False)
        ok = yield ("until", lambda: follow_all() == S.stored, cp.WAIT_S)
        check(ok, "with Active off, the red square's points are its keyed ones at every frame")
        check(key_times(S.follow) == S.keys, "with Active off, the red square's keys are where they were (%r)"
              % (key_times(S.follow),))
        yield ("sleep", RENDER_MS)
        gt.shot("curve_shape_export_off.png")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("build", state_build), ("driven shot", state_driven_shot), ("off", state_off)):
            yield from guarded(name, state())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
