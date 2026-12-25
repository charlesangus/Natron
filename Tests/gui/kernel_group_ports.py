"""A GUI test of a Group's port rows inside a Geo Kernel Graph. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m482-gui/group GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/kernel_group_ports.py <AppImage or build/fast/App/Natron>'

The Tab menu lists the Group inside a kernel graph and not in the root graph. A Group with two
Group Inputs and one Group Output draws an input row per Group Input, in order, and an output
row for the Group Output. Its output dragged onto an Add's input connects; a Group whose output
is a string, dragged onto the Add's other input, is refused. Renaming the Group Output keeps the
wire and relabels the row, and saving and reloading the project keeps rows and wire. Shift and
double-click on the Group dives into it.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 10.0
GRAPH = "GeoKernelGraph"
GROUP = "kernel_Group"
GROUP_INPUT = "kernel_GroupInput"
GROUP_OUTPUT = "kernel_GroupOutput"
ADD = "kernel_Add"

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg
    import tabtabtab_natron

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def children(group, plugin_id):
        return [n for n in group.getChildren() if n.getPluginID() == plugin_id]

    def connectors(app, group):
        """The Group's Group Inputs and Group Outputs, making the pair a new Group starts with
        when it was created without them."""
        if not children(group, GROUP_OUTPUT):
            first = sg.create(app, GROUP_INPUT, 0, 0, group)
            first.getParam("portName").setValue("in")
            last = sg.create(app, GROUP_OUTPUT, 0, 200, group)
            last.getParam("portName").setValue("out")
            last.connectInput(0, first)
        return children(group, GROUP_INPUT), children(group, GROUP_OUTPUT)

    def port_point(graph, name, side, port):
        item = pg.item_named(graph, side, name, port)
        require(item is not None, "%s draws its %s port %s" % (name, side, port))
        point = pg.view_point(graph, item)
        require(graph.viewport().rect().contains(point.toPoint()), "%s.%s is in view (at %r)" % (name, port, point))
        return point

    def drag(graph, start, end):
        pg.press(graph, start)
        pg.move_to(graph, start, end)
        pg.release(graph, end)

    def tab_menu_ids(view):
        popup, line_edit, list_view = yield from sg.open_tab_menu(view)
        require(popup is not None, "Tab opens the menu")
        ids = sg.listed_plugin_ids(tabtabtab_natron)
        sg.close_tab_menu(popup)
        yield ("sleep", SETTLE_MS)
        return ids

    def check_rows(graph, group_name, outputs, when):
        inputs = pg.names(graph, "input", group_name)
        drawn = pg.names(graph, "output", group_name)
        check(inputs == ["in", "in2"], "%s, the Group draws a row per Group Input in order (%r)" % (when, inputs))
        check(drawn == outputs, "%s, the Group draws a row per Group Output (%r)" % (when, drawn))

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("tab menu")
        root = sg.root_graph()
        require(root is not None, "the root graph is shown")
        ids = yield from tab_menu_ids(root)
        check(GROUP not in ids, "the root graph's Tab menu does not list the Group")

        gt.section("build")
        builder = sg.create(app, GRAPH, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        ids = yield from tab_menu_ids(graph)
        check(GROUP in ids, "the kernel graph's Tab menu lists the Group")

        group = sg.create(app, GROUP, -400, 0, builder)
        yield ("sleep", SETTLE_MS)
        inputs, outputs = connectors(app, group)
        require(len(inputs) == 1 and len(outputs) == 1, "a new Group has one Group Input and one Group Output")
        second = sg.create(app, GROUP_INPUT, 200, 0, group)
        second.getParam("portName").setValue("in2")
        group_output = outputs[0]

        mismatched = sg.create(app, GROUP, -400, 300, builder)
        yield ("sleep", SETTLE_MS)
        unused, string_outputs = connectors(app, mismatched)
        require(len(string_outputs) == 1, "the second Group has a Group Output")
        string_outputs[0].getParam("type").set("string")

        add = sg.create(app, ADD, 100, 100, builder)
        # The graph's own Input and Output nodes sit near the origin, under the Add's rows.
        for i, node in enumerate(n for n in builder.getChildren() if n.getPluginID() in ("kernel_GraphInput", "kernel_Output")):
            node.setPosition(1200 + 400 * i, 0)
        for port in ("input1", "input2"):
            if port not in list(add.getPorts()):
                require(add.showPort(port), "show Add's %s" % port)
        yield ("sleep", SETTLE_MS)

        graph = sg.graph_of(builder)
        graph.centerOn(QPointF(-100, 180))
        QApplication.processEvents()
        group_name = pg.full_name(builder, group)
        mismatched_name = pg.full_name(builder, mismatched)
        add_name = pg.full_name(builder, add)
        check_rows(graph, group_name, ["out"], "built")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")

        gt.section("drag an output")
        drag(graph, port_point(graph, group_name, "output", "out"), port_point(graph, add_name, "input", "input1"))
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(add, "input1") == group.getScriptName(), "the drop connects the Group to input1")
        check(add.getOutputForInput("input1") == "out", "input1 reads the Group's out (%r)" % add.getOutputForInput("input1"))

        gt.section("refuse a mismatched drag")
        drag(graph, port_point(graph, mismatched_name, "output", "out"), port_point(graph, add_name, "input", "input2"))
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(add, "input2") is None, "a string output dropped on a float input connects nothing")

        gt.section("rename the Group Output")
        group_output.getParam("portName").setValue("result")
        ok = yield ("until", lambda: pg.names(graph, "output", group_name) == ["result"], POLL_TIMEOUT_S)
        check(ok, "the output row is relabelled (%r)" % pg.names(graph, "output", group_name))
        check(sg.input_source(add, "input1") == group.getScriptName(), "the rename keeps the wire")
        check(add.getOutputForInput("input1") == "result", "input1 reads the renamed output (%r)" % add.getOutputForInput("input1"))
        check(pg.pipe_end(graph, add, "input1") is not None, "the wire into input1 is drawn")
        gt.shot("kernel-group-ports.png")

        gt.section("save and reload")
        builder_name = builder.getScriptName()
        group_script = group.getScriptName()
        add_script = add.getScriptName()
        path = os.path.join(os.path.abspath(gt.OUT), "kernel_group_ports.ntpz")
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        graph = yield from pg.show_builder(host, builder)
        group = host.getNode("%s.%s" % (builder_name, group_script))
        add = host.getNode("%s.%s" % (builder_name, add_script))
        require(group is not None and add is not None, "the Group and the Add are back")
        graph.centerOn(QPointF(-100, 180))
        QApplication.processEvents()
        ok = yield ("until", lambda: pg.names(graph, "output", group_name) == ["result"], POLL_TIMEOUT_S)
        check_rows(graph, group_name, ["result"], "reloaded")
        check(sg.input_source(add, "input1") == group_script, "the reloaded Add's input1 reads the Group")
        check(add.getOutputForInput("input1") == "result", "the reloaded input1 reads result (%r)" % add.getOutputForInput("input1"))
        check(sg.input_source(add, "input2") is None, "the reloaded input2 is unconnected")

        gt.section("dive in")
        title = pg.items(graph, "title", group_name)
        require(bool(title), "the Group draws a title")
        local = QPointF(pg.view_point(graph, title[0]))
        event = QMouseEvent(QEvent.MouseButtonDblClick, local, graph.viewport().mapToGlobal(local), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()
        ok = yield ("until", lambda: sg.graph_of(group) is not None, POLL_TIMEOUT_S)
        check(ok, "Shift and double-click on the Group opens its graph")
        report("NOTE graphs %r" % [g.objectName() for g in gt.widgets_of("NodeGraph")])

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
