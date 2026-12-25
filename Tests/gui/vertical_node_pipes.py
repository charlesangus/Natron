"""Pipes to and from vertical nodes follow their connectors' directions.

Builds Constant -> GeoDisplace's Image input (Classic -> Vertical), GeoPrimitive -> GeoDisplace
(Vertical -> Vertical) and GeoPrimitive -> Dot -> GeoTransform (a bend point between two vertical
nodes), and checks, for both Pipe Shape choices, that each pipe starts and ends on its connectors,
that a Bezier pipe leaves and enters along the connectors' directions and runs through the Dot
without a kink, and that a Straight pipe is a single line. Also checks that a
vertical node draws no pipe for an unconnected input or output while a classic one still does, and
that a pipe between two classic nodes stays a plain line. Drags pipes from a vertical node's output
and input connectors and checks, while each is held, that it is a curve leaving its connector
along the connector's direction under Bezier (entering a hovered target connector along that
connector's direction) and a straight line under Straight, ending at the cursor either way.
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
LONGER_ARROW = 60
PIPE_SHAPE_STRAIGHT = 0
PIPE_SHAPE_BEZIER = 1
PIPE_SHAPE_IDS = ["straight", "bezier"]
MOVE_TO, LINE_TO, CURVE_TO, CURVE_DATA = 0, 1, 2, 3
FRAME = (-150.0, -150.0, 1350.0, 650.0)
DRAG_CENTRE = (800.0, 300.0)
DRAG_STEPS = 6
# Where a held pipe's free end is taken, from the connector it is pulled from: clear of every node.
OUTPUT_PULL = (80.0, 120.0)
INPUT_PULL = (-120.0, -60.0)

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, QRectF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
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

    def same_node(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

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

    def check_no_stubs(label, node):
        """No unconnected input, mask or output of node has a visible pipe."""
        drawn = [i for i in [-1] + list(range(node.getMaxInputCount())) if edge(node, i)[1]]
        check(not drawn, "%s: unconnected %s draws no dangling pipe (visible edges %r)" % (label, node.getScriptName(), drawn))

    def frame():
        view = graph_view()
        view.resetTransform()
        view.fitInView(QRectF(*FRAME), Qt.KeepAspectRatio)
        view.viewport().update()
        QApplication.processEvents()

    def send_mouse(etype, scene_pos, button, buttons):
        view = graph_view()
        p = view.mapFromScene(scene_pos)
        QApplication.sendEvent(view.viewport(), QMouseEvent(etype, QPointF(p), view.viewport().mapToGlobal(QPointF(p)), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def press(pos):
        send_mouse(QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)

    def move(start, end):
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            send_mouse(QEvent.MouseMove, start + (end - start) * f, Qt.NoButton, Qt.LeftButton)

    def release(pos):
        send_mouse(QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def check_held(label, node, input_nb, cursor, bezier):
        """node's edge input_nb (-1 for its output), held at cursor, runs from its connector to the cursor."""
        _, visible, _, elements = edge(node, input_nb)
        check(visible, "%s is drawn" % label)
        check_shape(label, elements, bezier)
        if not elements:
            return
        start, c1, c2, end = ends(elements)
        from_output = input_nb < 0
        free, free_control = (end, c2) if from_output else (start, c1)
        check(dist(free, cursor) <= TOLERANCE, "%s ends at the cursor %s (got %s)" % (label, fmt(cursor), fmt(free)))
        if not bezier:
            return
        connector = anchor(node, input_nb)
        if from_output:
            check_vertical_end(label, start, c1, connector, True, True)
        else:
            check_vertical_end(label, end, c2, connector, True, False)
        if free_control is not None:
            facing = QPointF(-connector[1].x(), -connector[1].y())
            check(along(free_control - free, facing), "%s reaches the cursor as it would a connector facing its own %s (control %s)"
                  % (label, fmt(facing), fmt(free_control - free)))

    def drag_frame():
        view = graph_view()
        view.resetTransform()
        view.centerOn(QPointF(*DRAG_CENTRE))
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
        loose = make("Grade", 1300, 200)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        check_no_stubs("default lengths", lone)
        check(edge(loose, 0)[1] and edge(loose, -1)[1], "a classic node keeps its unconnected input and output stubs")
        set_pref("disconnectedArrowLength", default_arrow + LONGER_ARROW)
        yield ("sleep", SETTLE_MS)
        check_no_stubs("a longer disconnected arrow", lone)
        app.selectNode(lone, True)
        yield ("sleep", SETTLE_MS)
        check_no_stubs("selected", lone)
        app.clearSelection()
        require(lone.connectInput(0, prim), "connect the lone GeoTransform")
        yield ("sleep", SETTLE_MS)
        check(edge(lone, 0)[1], "a connected input draws its pipe")
        lone.disconnectInput(0)
        yield ("sleep", SETTLE_MS)
        check_no_stubs("disconnected again", lone)
        set_pref("disconnectedArrowLength", default_arrow)
        set_pref("pipeShape", PIPE_SHAPE_BEZIER)
        yield ("sleep", SETTLE_MS)
        check_pipes(nodes, True)

        section("drag")
        for bezier in (True, False):
            mode = "Bezier" if bezier else "Straight"
            set_pref("pipeShape", PIPE_SHAPE_BEZIER if bezier else PIPE_SHAPE_STRAIGHT)
            drag_frame()
            yield ("sleep", SETTLE_MS)

            out = anchor(lone, -1)[0]
            cursor = out + QPointF(*OUTPUT_PULL)
            press(out)
            move(out, cursor)
            check_held("%s pipe held from an output connector" % mode, lone, -1, cursor, bezier)
            target, target_dir = anchor(transform, 0)
            move(cursor, target)
            label = "%s pipe held over an input connector" % mode
            _, _, _, elements = edge(lone, -1)
            check_shape(label, elements, bezier)
            if bezier and elements:
                start, c1, c2, end = ends(elements)
                check_vertical_end(label, end, c2, (target, target_dir), True, False)
            move(target, cursor)
            release(cursor)
            yield ("sleep", SETTLE_MS)
            check(same_node(transform.getInput(0), bend), "%s: the held output pipe let go on empty space changes nothing" % mode)
            check(not edge(lone, -1)[0], "%s: the output pipe let go on empty space leaves only the connector" % mode)

            port = anchor(lone, 0)[0]
            cursor = port + QPointF(*INPUT_PULL)
            press(port)
            move(port, cursor)
            check_held("%s pipe held from an input connector" % mode, lone, 0, cursor, bezier)
            release(cursor)
            yield ("sleep", SETTLE_MS)
            check(lone.getInput(0) is None, "%s: the held input pipe let go on empty space connects nothing" % mode)
            check(not edge(lone, 0)[0], "%s: the input pipe let go on empty space leaves only the connector" % mode)
        set_pref("pipeShape", PIPE_SHAPE_BEZIER)
        yield ("sleep", SETTLE_MS)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
