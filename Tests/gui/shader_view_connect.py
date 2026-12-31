"""A GUI test of a Viewer inside a USDMaterialBuilder showing shader nodes. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/connect GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_connect.py <AppImage or build/fast/App/Natron>'

In the builder's graph, with the builder's own Viewer there:
  - selecting a node and pressing 1 shows it as input A, selecting another and pressing Shift+2
    shows it as input B, and the wipe compares them;
  - the Viewer's pipe leaves the shown node as a whole, clear of its output ports, and stays put
    when the Viewer's Layer shows another output;
  - dropping the Viewer's pipe on the second output port of a node with several outputs
    (MaterialX separate3: outr, outg, outb) picks that output's layer in the Viewer;
  - showing a node that lacks the picked layer puts the layer back to the default colour.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 15.0
DRAG_STEPS = 12
PIPE_END_OFFSET = 24
PORT_CLEARANCE = 8.0
SHADER_OUTPUT = "ShaderOutput"
WIPE_UNDER = 1
SEPARATE_X = -300
VIEWER_X = 200
VIEWER_Y = 500

try:
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, QRectF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent, QPainterPath
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def mtlx_id(node_name):
        found = [pid for pid in sg.mtlx_nodegroups() if pid.endswith("_" + node_name) or pid.endswith("." + node_name)]
        require(len(found) >= 1, "the MaterialX library has a %s node" % node_name)
        return sorted(found)[0]

    def send(graph, etype, pos, button, buttons):
        QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(pos), graph.viewport().mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def drag(graph, start, end):
        start, end = QPointF(start), QPointF(end)
        send(graph, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send(graph, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            send(graph, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
        QCursor.setPos(graph.viewport().mapToGlobal(end.toPoint()))
        QApplication.processEvents()
        send(graph, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def press_digit(graph, node, shift, digit=Qt.Key_1):
        """Selects node alone and presses digit (or Shift+digit) over the graph. Shift+N wires input
        N-1 on the B side, so Shift+1 and 1 both address input 0."""
        app.selectNode(node, True)
        yield from sg.focus_graph(graph)
        sg.key_click(graph, digit, Qt.ShiftModifier if shift else Qt.NoModifier)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def graph_viewer(builder):
        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        return viewers[0] if viewers else None

    def shows(viewer, input_nb, node):
        """Whether viewer's input input_nb reads node. Python reads the inputs renders use, which
        take a new connection only once the Viewer's current render ends, so callers poll this."""
        got = viewer.getInput(input_nb)
        return got is not None and got.getScriptName() == node.getScriptName()

    def layer_of(viewer):
        return str(viewer.getParam("layer").getLayer())

    def edge_centre(graph, viewer, input_nb):
        """The view point of the bend of viewer's input pipe input_nb, None when no pipe is shown.
        Edges carry their item data only once a drag has highlighted them, so the graph's hook is
        asked instead of the scene items."""
        got = QMetaObject.invokeMethod(graph, "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, viewer.getScriptName()), Q_ARG(int, input_nb))
        if not got or not got[1]:
            return None
        return QPointF(graph.mapFromScene(QPointF(got[2], got[3])))

    def pipe_source_end(graph, viewer, input_nb):
        """The scene point where viewer's input pipe input_nb leaves its source, None when no pipe
        is shown."""
        got = QMetaObject.invokeMethod(graph, "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, viewer.getScriptName()), Q_ARG(int, input_nb))
        if not got or len(got) < 7 or not got[1]:
            return None
        return QPointF(got[5], got[6])

    def nearest_port(graph, node_full, point):
        """The scene distance from point to the nearest output port node_full draws."""
        ports = pg.items(graph, "output", node_full)
        centres = [item.sceneBoundingRect().center() for item in ports]
        return min(((c.x() - point.x()) ** 2 + (c.y() - point.y()) ** 2) ** 0.5 for c in centres) if centres else None

    def clear_of_ports(graph, node_full, point, what):
        gap = nearest_port(graph, node_full, point) if point is not None else None
        check(gap is not None and gap >= PORT_CLEARANCE,
              "%s leaves the node as a whole, clear of its output ports (%r scene px from the nearest)" % (what, gap))

    def pipe_point_near(graph, viewer, input_nb, port_point):
        """A view point on viewer's input pipe input_nb, PIPE_END_OFFSET along the pipe from its end
        at port_point, so that a press there grabs the pipe rather than the port. The pipe's route
        depends on where the Viewer sits, so its drawn path is followed instead of a fixed step."""
        got = QMetaObject.invokeMethod(graph, "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, viewer.getScriptName()), Q_ARG(int, input_nb))
        if not got or len(got) < 10:
            return None
        elements = [(int(got[i]), QPointF(got[i + 1], got[i + 2])) for i in range(4, len(got) - 2, 3)]
        path = QPainterPath(elements[0][1])
        i = 1
        while i < len(elements):
            kind, point = elements[i]
            if kind == 2 and i + 2 < len(elements):
                path.cubicTo(point, elements[i + 1][1], elements[i + 2][1])
                i += 3
                continue
            path.lineTo(point)
            i += 1
        samples = [QPointF(graph.mapFromScene(path.pointAtPercent(k / 200.0))) for k in range(201)]

        def dist(a, b):
            return ((a.x() - b.x()) ** 2 + (a.y() - b.y()) ** 2) ** 0.5

        if dist(samples[-1], port_point) < dist(samples[0], port_point):
            samples.reverse()
        for point in samples[:100]:
            if dist(point, port_point) >= PIPE_END_OFFSET:
                return point
        return None

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        builder_name = builder.getScriptName()

        separate = sg.create(app, mtlx_id("separate3"), SEPARATE_X, 0, builder)
        single = sg.create(app, mtlx_id("add"), 0, 300, builder)
        other = sg.create(app, mtlx_id("multiply"), 400, 300, builder)
        viewer = graph_viewer(builder)
        require(viewer is not None, "the builder holds its own Viewer")
        # The builder parks its Viewer under the Output, where the add node lands; a pipe between
        # overlapping nodes is too short to grab clear of the port.
        viewer.setPosition(VIEWER_X, VIEWER_Y)
        yield ("sleep", SETTLE_MS)
        pg.frame(graph, separate)
        separate_full = pg.full_name(builder, separate)
        outputs = pg.names(graph, "output", separate_full)
        require(len(outputs) >= 3, "separate3 shows its outputs (%r)" % outputs)

        gt.section("number keys and wipe")
        yield from press_digit(graph, single, False)
        ok = yield ("until", lambda: shows(viewer, 0, single), POLL_TIMEOUT_S)
        check(ok, "pressing 1 connects the Viewer's first input to the selected shader node")
        yield from press_digit(graph, other, True, Qt.Key_2)
        ok = yield ("until", lambda: shows(viewer, 1, other), POLL_TIMEOUT_S)
        if not ok:
            fw = QApplication.focusWidget()
            aw = QApplication.activeWindow()
            report("NOTE after Shift+2 focus %r active %r selected %r inputs %r" % (
                gt.class_name(fw) if fw else None, gt.class_name(aw) if aw else None,
                [n.getScriptName() for n in app.getSelectedNodes(builder)] if hasattr(app, "getSelectedNodes") else None,
                [viewer.getInput(i).getScriptName() if viewer.getInput(i) else None for i in range(3)]))
            fw = aw = None
        check(ok, "pressing Shift+2 connects the Viewer's second input to the selected shader node")
        a_input = viewer.getParam("aInput").getValue()
        b_input = viewer.getParam("bInput").getValue()
        check(a_input != b_input and b_input >= 0, "A and B show different inputs (%r, %r)" % (a_input, b_input))
        viewer.getParam("operation").setValue(WIPE_UNDER)
        yield ("sleep", SETTLE_MS)
        check(viewer.getParam("operation").getValue() == WIPE_UNDER, "the wipe stays on between two shader nodes")

        gt.section("drop on an output port")
        second = outputs[1]
        port = pg.item_named(graph, "output", separate_full, second)
        require(port is not None, "separate3 draws its %s port" % second)
        require(edge_centre(graph, viewer, 0) is not None, "the Viewer's first input has a pipe to drag")
        single_full = pg.full_name(builder, single)
        single_outputs = pg.names(graph, "output", single_full)
        require(len(single_outputs) >= 1, "the shown node draws an output port (%r)" % single_outputs)
        source_end = pipe_source_end(graph, viewer, 0)
        require(source_end is not None, "the Viewer's pipe has a source end")
        target_scene = port.sceneBoundingRect().center()
        graph.centerOn(QPointF((source_end.x() + target_scene.x()) / 2.0, (source_end.y() + target_scene.y()) / 2.0))
        QApplication.processEvents()
        view_rect = graph.viewport().rect()
        if not (view_rect.contains(graph.mapFromScene(source_end)) and view_rect.contains(graph.mapFromScene(target_scene))):
            # fitInView only runs when the points do not fit, so it can only zoom out.
            margin = 80.0
            span = QRectF(source_end, target_scene).normalized().adjusted(-margin, -margin, margin, margin)
            graph.fitInView(span, Qt.KeepAspectRatio)
            QApplication.processEvents()
        # The drop rebuilds the ports, which deletes the item behind this wrapper.
        port = None
        clear_of_ports(graph, single_full, source_end, "the Viewer's pipe from the add node")
        source_point = QPointF(graph.mapFromScene(source_end))
        start = pipe_point_near(graph, viewer, 0, source_point)
        if start is None:
            got = QMetaObject.invokeMethod(graph, "edgeGeometry", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                           Q_ARG(str, viewer.getScriptName()), Q_ARG(int, 0))
            report("NOTE the Viewer's pipe %r; its source end at %r" % (list(got or []), source_point))
        require(start is not None, "the Viewer's pipe can be grabbed near its source end")
        port = pg.item_named(graph, "output", separate_full, second)
        require(port is not None, "separate3 still draws its %s port" % second)
        target = pg.view_point(graph, port)
        require(graph.viewport().rect().contains(start.toPoint()) and graph.viewport().rect().contains(target.toPoint()),
                "the pipe's source end and the %s port are both in view (%r, %r)" % (second, start, target))
        drag(graph, start, target)
        ok = yield ("until", lambda: shows(viewer, 0, separate), POLL_TIMEOUT_S)
        if not ok:
            got = viewer.getInput(0)
            report("NOTE after the drop the Viewer's input 0 is %r; pipe source end %r, port %r"
                    % (got.getScriptName() if got else None, source_point, target))
        require(ok, "dropping the pipe on separate3 connects it")
        picked = layer_of(viewer)
        check(second in picked, "dropping on %s picks that output's layer (%r)" % (second, picked))

        gt.section("pipe stays on the node as the layer changes")
        dropped_end = pipe_source_end(graph, viewer, 0)
        clear_of_ports(graph, separate_full, dropped_end, "the Viewer's pipe from separate3")
        third = outputs[2]
        viewer.getParam("layer").setLayer(picked.replace(second, third))
        yield ("sleep", SETTLE_MS)
        check(third in layer_of(viewer), "the Layer now shows %s (%r)" % (third, layer_of(viewer)))
        moved_end = pipe_source_end(graph, viewer, 0)
        check(dropped_end is not None and moved_end is not None and pg.near(dropped_end, moved_end),
              "the Viewer's pipe does not move when the Layer changes (%r, %r)" % (dropped_end, moved_end))

        gt.section("fall back to colour")
        yield from press_digit(graph, single, False)
        ok = yield ("until", lambda: shows(viewer, 0, single), POLL_TIMEOUT_S)
        check(ok, "pressing 1 shows the single-output node")
        fallback = layer_of(viewer)
        check(second not in fallback, "a node without %s leaves the layer on colour (%r)" % (second, fallback))
        gt.shot("shader_view_connect_end.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
