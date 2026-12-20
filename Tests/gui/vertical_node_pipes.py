"""Pipes to and from vertical nodes follow their connectors' directions.

Builds Constant -> GeoDisplace's Image input (Classic -> Vertical), GeoPrimitive -> GeoDisplace
(Vertical -> Vertical) and GeoPrimitive -> Dot -> GeoTransform (a bend point between two vertical
nodes), and checks, for both Pipe Shape choices, that each pipe starts and ends on its connectors,
that a Bezier pipe leaves and enters along the connectors' directions and runs through the Dot
without a kink, and that a Straight pipe is a single line. Also checks the unconnected input and
output stubs of a vertical node, and that a pipe between two classic nodes stays a plain line.
Shots the graph with Bezier and with Straight pipes, one file each.
"""

import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
TOLERANCE = 1.5
PARALLEL_TOLERANCE = 0.02
STUB_SLACK = 30.0
LONGER_ARROW = 60
PIPE_SHAPE_STRAIGHT = 0
PIPE_SHAPE_BEZIER = 1
PIPE_SHAPE_IDS = ["straight", "bezier"]
MOVE_TO, LINE_TO, CURVE_TO, CURVE_DATA = 0, 1, 2, 3
FRAME = (-150.0, -150.0, 1350.0, 650.0)

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QPointF, QRectF, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run, section, widgets_of

    settings = NatronEngine.natron.getSettings()
    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def set_pref(name, value):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def edge(node, input_nb):
        """(is pipe, visible, bend point, [(type, point)]) of node's input edge input_nb, -1 for its output edge."""
        got = QMetaObject.invokeMethod(graph_view(), "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))
        require(bool(got), "%s has edge %d" % (node.getScriptName(), input_nb))
        elements = [(int(got[i]), QPointF(got[i + 1], got[i + 2])) for i in range(4, len(got), 3)]
        return bool(got[0]), bool(got[1]), QPointF(got[2], got[3]), elements

    def anchor(node, input_nb):
        """(scene point, unit direction) of node's connector input_nb, -1 for its output."""
        got = QMetaObject.invokeMethod(graph_view(), "connectorAnchor", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))
        require(bool(got), "%s has connector %d" % (node.getScriptName(), input_nb))
        return QPointF(got[0], got[1]), QPointF(got[2], got[3])

    def dist(a, b):
        return math.hypot(a.x() - b.x(), a.y() - b.y())

    def unit(v):
        n = math.hypot(v.x(), v.y())
        return QPointF(v.x() / n, v.y() / n) if n > 0 else QPointF()

    def cross(a, b):
        return a.x() * b.y() - a.y() * b.x()

    def dot(a, b):
        return a.x() * b.x() + a.y() * b.y()

    def along(v, direction):
        """Whether v points the way of the unit vector direction."""
        u = unit(v)
        return abs(cross(u, direction)) <= PARALLEL_TOLERANCE and dot(u, direction) > 0

    def fmt(p):
        return "(%.1f, %.1f)" % (p.x(), p.y())

    def on_outline(p, node):
        """Whether p lies on node's box outline."""
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        inside = x - TOLERANCE <= p.x() <= x + w + TOLERANCE and y - TOLERANCE <= p.y() <= y + h + TOLERANCE
        edge_dist = min(abs(p.x() - x), abs(p.x() - x - w), abs(p.y() - y), abs(p.y() - y - h))
        return inside and edge_dist <= TOLERANCE

    def curve_points(elements):
        """(start, first control, second control, end) of a path made of one cubic, or None."""
        types = [t for t, _ in elements]
        if types != [MOVE_TO, CURVE_TO, CURVE_DATA, CURVE_DATA]:
            return None
        return tuple(p for _, p in elements)

    def check_shape(label, elements, bezier):
        if bezier:
            ok = curve_points(elements) is not None
            check(ok, "%s is one cubic curve (element types %r)" % (label, [t for t, _ in elements]))
        else:
            types = [t for t, _ in elements]
            check(types == [MOVE_TO, LINE_TO], "%s is one straight line (element types %r)" % (label, types))

    def check_vertical_end(label, point, control, connector, bezier, is_start):
        where, direction = connector
        end = "starts" if is_start else "ends"
        check(dist(point, where) <= TOLERANCE, "%s %s on its connector %s (got %s)" % (label, end, fmt(where), fmt(point)))
        if bezier and control is not None:
            check(along(control - point, direction), "%s %s along its connector's direction %s (control %s)"
                  % (label, "leaves" if is_start else "enters", fmt(direction), fmt(control - point)))

    def ends(elements):
        """(start, first control, second control, end); the controls are None for a line."""
        if len(elements) == 4:
            return elements[0][1], elements[1][1], elements[2][1], elements[3][1]
        return elements[0][1], None, None, elements[-1][1]

    def check_pipes(nodes, bezier):
        constant, prim, displace, prim2, bend, transform = nodes
        mode = "Bezier" if bezier else "Straight"

        label = "%s Classic -> Vertical pipe" % mode
        is_pipe, visible, _, elements = edge(displace, 1)
        check(is_pipe and visible, "%s is a visible pipe" % label)
        check_shape(label, elements, bezier)
        start, c1, c2, end = ends(elements)
        check(on_outline(start, constant), "%s starts on the Constant's outline (got %s)" % (label, fmt(start)))
        check_vertical_end(label, end, c2, anchor(displace, 1), bezier, False)

        label = "%s Vertical -> Vertical pipe" % mode
        is_pipe, visible, _, elements = edge(displace, 0)
        check(is_pipe and visible, "%s is a visible pipe" % label)
        check_shape(label, elements, bezier)
        start, c1, c2, end = ends(elements)
        check_vertical_end(label, start, c1, anchor(prim, -1), bezier, True)
        check_vertical_end(label, end, c2, anchor(displace, 0), bezier, False)

        label = "%s pipe into the Dot" % mode
        is_pipe, _, _, into = edge(bend, 0)
        check(is_pipe, "%s is a pipe" % label)
        check_shape(label, into, bezier)
        in_start, _, in_c2, in_end = ends(into)
        check_vertical_end(label, in_start, ends(into)[1], anchor(prim2, -1), bezier, True)
        label = "%s pipe out of the Dot" % mode
        is_pipe, _, _, out = edge(transform, 0)
        check(is_pipe, "%s is a pipe" % label)
        check_shape(label, out, bezier)
        out_start, out_c1, _, out_end = ends(out)
        check_vertical_end(label, out_end, ends(out)[2], anchor(transform, 0), bezier, False)

        centre = anchor(bend, -1)[0]
        if bezier and in_c2 is not None and out_c1 is not None:
            a = unit(in_c2 - centre)
            b = unit(out_c1 - centre)
            check(abs(cross(a, b)) <= PARALLEL_TOLERANCE and dot(a, b) < 0,
                  "the curves meet at the Dot without a kink (in %s, out %s)" % (fmt(a), fmt(b)))
            check(abs(cross(unit(in_end - centre), a)) <= PARALLEL_TOLERANCE,
                  "the curve into the Dot ends on its through line (%s)" % fmt(in_end))
            check(abs(cross(unit(out_start - centre), b)) <= PARALLEL_TOLERANCE,
                  "the curve out of the Dot starts on its through line (%s)" % fmt(out_start))
        elif not bezier:
            towards_source = unit(anchor(prim2, -1)[0] - centre)
            towards_dest = unit(anchor(transform, 0)[0] - centre)
            check(abs(cross(unit(in_end - centre), towards_source)) <= PARALLEL_TOLERANCE,
                  "the line into the Dot points at its centre (%s)" % fmt(in_end))
            check(abs(cross(unit(out_start - centre), towards_dest)) <= PARALLEL_TOLERANCE,
                  "the line out of the Dot leaves from its centre (%s)" % fmt(out_start))

    def mask_inputs(node):
        """The inputs of node whose connectors enter from the right."""
        found = []
        for i in range(node.getMaxInputCount()):
            direction = anchor(node, i)[1]
            if abs(direction.x() - 1.0) <= PARALLEL_TOLERANCE and abs(direction.y()) <= PARALLEL_TOLERANCE:
                found.append(i)
        return found

    def stub(node, input_nb):
        """(visible, node end, far end) of a dangling edge."""
        _, visible, _, elements = edge(node, input_nb)
        if input_nb < 0:
            return visible, elements[0][1], elements[-1][1]
        return visible, elements[-1][1], elements[0][1]

    def check_stubs(lone, label):
        arrow = settings.getParam("disconnectedArrowLength").getValue()
        stub_length = settings.getParam("outputStubLength").getValue()
        visible, near_end, far_end = stub(lone, 0)
        where, _ = anchor(lone, 0)
        length = dist(near_end, far_end)
        check(visible, "%s: the unconnected input stub is visible" % label)
        check(dist(near_end, where) <= TOLERANCE, "%s: the input stub starts on its connector (got %s)" % (label, fmt(near_end)))
        check(along(far_end - near_end, QPointF(0, -1)), "%s: the input stub points up (%s)" % (label, fmt(far_end - near_end)))
        check(arrow <= length <= arrow + STUB_SLACK, "%s: the input stub is %g long past its connector (got %.1f)"
              % (label, arrow, length))
        visible, near_end, far_end = stub(lone, -1)
        where, _ = anchor(lone, -1)
        length = dist(near_end, far_end)
        check(visible, "%s: the unconnected output stub is visible" % label)
        check(dist(near_end, where) <= TOLERANCE, "%s: the output stub starts on its connector (got %s)" % (label, fmt(near_end)))
        check(along(far_end - near_end, QPointF(0, 1)), "%s: the output stub points down (%s)" % (label, fmt(far_end - near_end)))
        check(stub_length <= length <= stub_length + STUB_SLACK, "%s: the output stub is %g long past its connector (got %.1f)"
              % (label, stub_length, length))
        return length

    def frame():
        view = graph_view()
        view.resetTransform()
        view.fitInView(QRectF(*FRAME), Qt.KeepAspectRatio)
        view.viewport().update()
        QApplication.processEvents()

    def save_view(name):
        QApplication.processEvents()
        vp = graph_view().viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def steps():
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        gt.close_all_panels()

        section("preference")
        shape = settings.getParam("pipeShape")
        require(shape is not None, "Preferences have a parameter named pipeShape")
        check(shape.getLabel() == "Pipe Shape", "pipeShape is labelled 'Pipe Shape' (got %r)" % shape.getLabel())
        check(shape.getDefaultValue() == PIPE_SHAPE_BEZIER, "pipeShape defaults to Bezier (got %r)" % shape.getDefaultValue())
        options = [str(o) for o in shape.getOptions()]
        check(options == PIPE_SHAPE_IDS, "the pipe shapes are %r (got %r)" % (PIPE_SHAPE_IDS, options))
        set_pref("pipeShape", PIPE_SHAPE_BEZIER)

        section("setup")
        constant = make("Constant", 0, 0)
        prim = make("GeoPrimitive", 300, 0)
        displace = make("GeoDisplace", 150, 300)
        prim2 = make("GeoPrimitive", 650, 0)
        bend = make("Dot", 760, 180)
        transform = make("GeoTransform", 600, 350)
        lone = make("GeoTransform", 1000, 200)
        source2 = make("Constant", 1000, -100)
        grade = make("Grade", 1000, 50)
        require(displace.connectInput(0, prim), "connect GeoPrimitive into GeoDisplace's Source")
        require(displace.connectInput(1, constant), "connect the Constant into GeoDisplace's Image")
        require(bend.connectInput(0, prim2), "connect the second GeoPrimitive into the Dot")
        require(transform.connectInput(0, bend), "connect the Dot into GeoTransform")
        require(grade.connectInput(0, source2), "connect the second Constant into the Grade")
        app.clearSelection()
        frame()
        yield ("sleep", SETTLE_MS)
        nodes = (constant, prim, displace, prim2, bend, transform)

        section("classic pipes")
        is_pipe, visible, _, elements = edge(grade, 0)
        check(visible and not is_pipe, "a pipe between two classic nodes stays a plain line")
        check([t for t, _ in elements] == [MOVE_TO, LINE_TO], "the classic pipe is a single line")

        section("bezier")
        check_pipes(nodes, True)
        save_view("vertical_pipes_bezier.png")

        section("straight")
        set_pref("pipeShape", PIPE_SHAPE_STRAIGHT)
        yield ("sleep", SETTLE_MS)
        check_pipes(nodes, False)
        frame()
        yield ("sleep", SETTLE_MS)
        save_view("vertical_pipes_straight.png")

        section("mask")
        masked = [(node, i) for node in (displace, transform, lone) for i in mask_inputs(node)]
        if not masked:
            report("NOTE no vertical node has a mask input, so the mask pipe is not exercised")
        for node, i in masked[:1]:
            mask_source = make("GeoPrimitive", 1300, 0)
            require(node.connectInput(i, mask_source), "connect a mask into %s input %d" % (node.getScriptName(), i))
            yield ("sleep", SETTLE_MS)
            for bezier in (False, True):
                set_pref("pipeShape", PIPE_SHAPE_BEZIER if bezier else PIPE_SHAPE_STRAIGHT)
                yield ("sleep", SETTLE_MS)
                label = "%s mask pipe" % ("Bezier" if bezier else "Straight")
                is_pipe, _, _, elements = edge(node, i)
                check(is_pipe, "%s is a pipe" % label)
                check_shape(label, elements, bezier)
                start, c1, c2, end = ends(elements)
                check_vertical_end(label, start, c1, anchor(mask_source, -1), bezier, True)
                check_vertical_end(label, end, c2, anchor(node, i), bezier, False)
            node.disconnectInput(i)
            set_pref("pipeShape", PIPE_SHAPE_STRAIGHT)
            yield ("sleep", SETTLE_MS)

        section("stubs")
        default_arrow = settings.getParam("disconnectedArrowLength").getValue()
        check_stubs(lone, "default lengths")
        set_pref("disconnectedArrowLength", default_arrow + LONGER_ARROW)
        yield ("sleep", SETTLE_MS)
        check_stubs(lone, "a longer disconnected arrow")
        set_pref("disconnectedArrowLength", default_arrow)
        set_pref("pipeShape", PIPE_SHAPE_BEZIER)
        yield ("sleep", SETTLE_MS)
        check_pipes(nodes, True)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
