"""The Node Graph's link lines for Curve Network exports across a Group and beside an expression.

Builds CurveNetwork1 -> Noise -> Export1 targeting ExportGroup.InnerTransform.translate.x, the Transform
inside ExportGroup, and Export2 targeting RootTransform.translate.x at the root, RootTransform.translate.y
reading the Noise through a curveNet() expression. The main graph draws one export line from the
network to ExportGroup, which names ExportGroup.InnerTransform.translate in its tool tip; ExportGroup's own graph
draws none, as no node there stands for the network. Between the network and RootTransform the export
line and the curveNet() expression line are drawn side by side: parallel, LINE_SPACING apart and
centred on the run between the two nodes. Clearing the expression drops its line.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_export_link_lines.py <Natron binary>

Shots: curve_export_link_lines_group.png (the main graph with the line to ExportGroup),
curve_export_link_lines_pair.png (the doubled line between the network and RootTransform).
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 300
SETTLE_MS = 500
FPS = 24.0
FIRST, LAST = 1, 25
CURVE = "translate_x"
GROUP = "ExportGroup"
INNER = "InnerTransform"
PAIR = "RootTransform"
GROUP_TARGET = GROUP + "." + INNER + ".translate"
# LINK_ARROW_PARALLEL_SPACING in Gui/Edge.cpp, in scene units.
LINE_SPACING = 6.0
TOLERANCE = 0.5
# How far a line's end may sit from the centre of its node's box, as the box the line is run
# from is the node's outline, not quite the getPosition()/getSize() box.
CENTRE_TOLERANCE = 4.0

try:
    from PySide6.QtCore import QRectF
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from guitest import check, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _keepalive = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        group = None
        group_graph = None
        inner = None
        network = None
        noise = None
        pair = None

    S = Session()

    def driver_of(node):
        return str(node.getParam("translate").getCurveDriver(0) or "")

    def visible_lines(graph, mark):
        """(tool tip, scene p1, scene p2) of graph's visible lines whose tool tip holds mark."""
        out = []
        for item in (graph.items() if graph is not None else []):
            try:
                if not item.isVisible():
                    continue
                tip = item.toolTip().replace("&nbsp;", " ")
                if mark not in tip or not hasattr(item, "line"):
                    continue
                line = item.line()
                out.append((tip, item.mapToScene(line.p1()), item.mapToScene(line.p2())))
            except RuntimeError:
                continue
        return out

    def root_lines(mark):
        graph = sgu.root_graph()
        if graph is not None:
            _keepalive["root"] = graph
        return visible_lines(graph, mark)

    def centre(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return QRectF(x, y, w, h).center()

    def distance(a, b):
        return math.hypot(a.x() - b.x(), a.y() - b.y())

    def ends_at(line, a, b):
        """Whether the line runs between the centres of nodes a and b, either way round."""
        p1, p2 = line[1], line[2]
        ca, cb = centre(a), centre(b)
        forward = distance(p1, ca) <= CENTRE_TOLERANCE and distance(p2, cb) <= CENTRE_TOLERANCE
        backward = distance(p1, cb) <= CENTRE_TOLERANCE and distance(p2, ca) <= CENTRE_TOLERANCE
        return forward or backward

    def group_line_shown():
        return len([l for l in root_lines("(driven)") if GROUP_TARGET in l[0]]) == 1

    def pair_lines():
        driven = [l for l in root_lines("(driven)") if PAIR + ".translate" in l[0]]
        expression = [l for l in root_lines("(curveNet)") if PAIR + ".translate" in l[0]]
        return driven, expression

    def pair_shown():
        driven, expression = pair_lines()
        return len(driven) == 1 and len(expression) == 1

    def offset_between(a, b):
        """The signed distance of line b from line a, along a's normal, and whether they are parallel."""
        ax, ay = a[2].x() - a[1].x(), a[2].y() - a[1].y()
        bx, by = b[2].x() - b[1].x(), b[2].y() - b[1].y()
        la, lb = math.hypot(ax, ay), math.hypot(bx, by)
        if la == 0 or lb == 0:
            return None, False
        parallel = abs(ax * by - ay * bx) / (la * lb) < 1e-3
        nx, ny = -ay / la, ax / la
        return (b[1].x() - a[1].x()) * nx + (b[1].y() - a[1].y()) * ny, parallel

    def frame(graph, nodes):
        rect = None
        for node in nodes:
            x, y = node.getPosition()[0:2]
            w, h = node.getSize()[0:2]
            r = QRectF(x, y, w, h)
            rect = r if rect is None else rect.united(r)
        rect = rect.adjusted(-120, -120, 120, 120)
        vp = graph.viewport()
        zoom = min(1.5, vp.width() / rect.width(), vp.height() / rect.height())
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn(rect.center())
        QApplication.processEvents()

    def state_build():
        gt.section("build")
        S.group = sgu.create(app, "Group", 0, 0)
        # The Group's graph keeps the object name of its first label, so look it up before renaming.
        S.group_graph = sgu.graph_of(S.group)
        require(S.group_graph is not None, "found the Group's graph")
        _keepalive["inner"] = S.group_graph
        require(S.group.setScriptName(GROUP), "renamed the Group to %s" % GROUP)
        S.inner = sgu.create(app, "Transform", 0, 0, S.group)
        require(S.inner.setScriptName(INNER), "renamed the Group's Transform to %s" % INNER)
        S.pair = sgu.create(app, "Transform", 0, 400)
        require(S.pair.setScriptName(PAIR), "renamed the root Transform to %s" % PAIR)

        S.network = sgu.create(app, "CurveNetwork", 450, -150)
        noise = S.noise = sgu.create(app, "curve_Noise", 0, -200, S.network)
        noise.getParam("curveName").setValue(CURVE)
        noise.getParam("amplitude").setValue(100.0)
        to_group = sgu.create(app, "curve_Export", -150, -100, S.network)
        to_pair = sgu.create(app, "curve_Export", 150, -100, S.network)
        check(cp.connect(noise, to_group, "in"), "Export1 reads Noise")
        check(cp.connect(noise, to_pair, "in"), "Export2 reads Noise")
        to_group.getParam("targets").setValue(GROUP_TARGET + ".x")
        to_pair.getParam("targets").setValue(PAIR + ".translate.x")
        ok = yield ("until", lambda: bool(driver_of(S.inner)) and bool(driver_of(S.pair)), cp.WAIT_S)
        require(ok, "the exports drive both Transforms (%r, %r)" % (driver_of(S.inner), driver_of(S.pair)))
        read = 'curveNet("%s/%s/%s")' % (S.network.getScriptName(), S.noise.getScriptName(), CURVE)
        require(S.pair.getParam("translate").setExpression(read, False, 1),
                "set %s on %s.translate.y" % (read, PAIR))

    def state_group():
        gt.section("group")
        graph = sgu.show_root_graph(app)
        require(graph is not None, "the main graph is showing")
        ok = yield ("until", group_line_shown, cp.WAIT_S)
        check(ok, "the main graph draws one export line from the network to the Group (%r)"
              % [l[0] for l in root_lines("(driven)")])
        lines = [l for l in root_lines("(driven)") if GROUP + "." + INNER in l[0]]
        if lines:
            check(ends_at(lines[0], S.network, S.group), "the line runs between the network and the Group centred")
        frame(graph, (S.group, S.network, S.pair))
        yield ("sleep", SETTLE_MS)
        gt.shot("curve_export_link_lines_group.png")

        require(sgu.open_graph(app, S.group), "%s's graph is showing" % GROUP)
        yield ("sleep", SETTLE_MS)
        inner = S.group_graph
        check(not visible_lines(inner, "(driven)"),
              "%s's graph draws no export line (%r)" % (GROUP, [l[0] for l in visible_lines(inner, "(driven)")]))

    def state_pair():
        gt.section("pair")
        graph = sgu.show_root_graph(app)
        require(graph is not None, "the main graph is showing")
        ok = yield ("until", pair_shown, cp.WAIT_S)
        driven, expression = pair_lines()
        require(ok, "the main graph draws an export and a curveNet() expression line to the root Transform (%d, %d)"
                % (len(driven), len(expression)))
        offset, parallel = offset_between(driven[0], expression[0])
        check(parallel, "the export and curveNet() expression lines are parallel")
        check(offset is not None and abs(abs(offset) - LINE_SPACING) <= TOLERANCE,
              "the two lines are %.1f apart (%r)" % (LINE_SPACING, offset))
        mid1 = (driven[0][1] + expression[0][1]) / 2.0
        mid2 = (driven[0][2] + expression[0][2]) / 2.0
        check(ends_at(("centre", mid1, mid2), S.pair, S.network),
              "the two lines are centred on the run between the root Transform and the network")
        frame(graph, (S.pair, S.network))
        yield ("sleep", SETTLE_MS)
        gt.shot("curve_export_link_lines_pair.png")

        gt.section("pair, expression cleared")
        check(S.pair.getParam("translate").setExpression("", False, 1), "cleared the expression on %s.translate.y" % PAIR)
        ok = yield ("until", lambda: not pair_lines()[1], cp.WAIT_S)
        check(ok, "clearing the curveNet() expression drops its line")
        driven = pair_lines()[0]
        check(len(driven) == 1 and ends_at(driven[0], S.pair, S.network),
              "the export line alone runs centred between the two nodes again")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("build", state_build), ("group", state_group), ("pair", state_pair)):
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
