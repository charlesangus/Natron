"""A GUI test of a Viewer inside a USDMaterialBuilder showing shader nodes. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/connect GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_connect.py <AppImage or build/fast/App/Natron>'

In the builder's graph, with the builder's own Viewer there:
  - selecting a node and pressing 1 shows it as input A, selecting another and pressing Shift+1
    shows it as input B, and the wipe compares them;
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
SHADER_OUTPUT = "ShaderOutput"
WIPE_UNDER = 1

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent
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

    def press_digit(graph, node, shift):
        """Selects node alone and presses 1 (or Shift+1) over the graph."""
        app.selectNode(node, False)
        yield from sg.focus_graph(graph)
        sg.key_click(graph, Qt.Key_1, Qt.ShiftModifier if shift else Qt.NoModifier)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def graph_viewer(builder):
        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        return viewers[0] if viewers else None

    def layer_of(viewer):
        return str(viewer.getParam("layer").getLayer())

    def edge_centre(graph, viewer, input_nb):
        full = viewer.getScriptName()
        for item in graph.scene().items():
            if item.data(2) == "classicEdge" and item.data(5) == full and item.data(4) == input_nb:
                return QPointF(graph.mapFromScene(item.sceneBoundingRect().center()))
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

        separate = sg.create(app, mtlx_id("separate3"), 0, 0, builder)
        single = sg.create(app, mtlx_id("add"), 0, 300, builder)
        other = sg.create(app, mtlx_id("multiply"), 400, 300, builder)
        viewer = graph_viewer(builder)
        require(viewer is not None, "the builder holds its own Viewer")
        yield ("sleep", SETTLE_MS)
        pg.frame(graph, separate)
        separate_full = pg.full_name(builder, separate)
        outputs = pg.names(graph, "output", separate_full)
        require(len(outputs) >= 3, "separate3 shows its outputs (%r)" % outputs)

        gt.section("number keys and wipe")
        yield from press_digit(graph, single, False)
        check(viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == single.getScriptName(),
              "pressing 1 connects the Viewer's first input to the selected shader node")
        yield from press_digit(graph, other, True)
        check(viewer.getInput(1) is not None and viewer.getInput(1).getScriptName() == other.getScriptName(),
              "pressing Shift+1 connects the Viewer's second input to the selected shader node")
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
        start = edge_centre(graph, viewer, 0)
        require(start is not None, "the Viewer's first input has a pipe to drag")
        drag(graph, start, pg.view_point(graph, port))
        yield ("sleep", SETTLE_MS)
        require(viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == separate.getScriptName(),
                "dropping the pipe on separate3 connects it")
        picked = layer_of(viewer)
        check(second in picked, "dropping on %s picks that output's layer (%r)" % (second, picked))

        gt.section("fall back to colour")
        yield from press_digit(graph, single, False)
        check(viewer.getInput(0).getScriptName() == single.getScriptName(), "pressing 1 shows the single-output node")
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
