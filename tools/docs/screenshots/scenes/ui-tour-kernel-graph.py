"""Docs screenshot: a Geo Kernel Graph's network in its graph tab and its result in the 3D view, the whole window.

A GeoPrimitive grid, selected, gets a Geo Kernel Graph from the nodes menu, which wires the grid in
and holds Input0, Input1 and an Output. Inside, Input0's P runs through a kernel Noise and a
kernel Multiply by a kernel Parameter named amp into the Output's P, so the Viewer's 3D view draws
the grid displaced by noise while the kernel graph's tab shows the network. The kernel nodes list
every attribute as a port, so they are tall: the tab is moved into the full-height pane on the right
and the nodes are stacked by their own sizes.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

GRAPH = "GeoKernelGraph"
GRID = 1
GRID_DIVISIONS = 24
PARAMETER = "amp"
AMPLITUDE = 0.4
MOST_ZOOM = 1.0
GAP = 60
SIDE_GAP = 80

try:
    import NatronGui
    from PySide6.QtWidgets import QApplication

    import _docshot as ds
    import _uitour as ut
    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sg

    def nodes_menu_action(plugin_id):
        def walk(menu):
            for a in menu.actions():
                sub = gt.menu_of(a)
                if sub is not None:
                    found = walk(sub)
                    if found is not None:
                        return found
                elif a.property("natronPluginID") == plugin_id:
                    return a
            return None
        return walk(NatronGui.natron.nodesMenu())

    def children(group, plugin_id):
        return [n for n in group.getChildren() if n.getPluginID() == plugin_id]

    def build(app):
        grid = ds.create(app, "GeoPrimitive", 0, 0)
        ds.param(grid, "type").setValue(GRID)
        ds.param(grid, "gridRows").setValue(GRID_DIVISIONS)
        ds.param(grid, "gridColumns").setValue(GRID_DIVISIONS)
        app.clearSelection()
        app.selectNode(grid, True)
        action = nodes_menu_action(GRAPH)
        gt.require(action is not None, "the nodes menu lists %s" % GRAPH)
        action.trigger()
        ok = yield ("until", lambda: bool(children(app, GRAPH)), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the nodes menu creates a %s" % GRAPH)
        builder = children(app, GRAPH)[0]
        builder.setPosition(0, 150)
        gt.close_all_panels()
        if builder.getInput(0) is None:
            ds.connect(builder, 0, grid)
        viewer = ds.viewer(app, builder)
        viewer.setPosition(0, 300)
        yield from ut.show_scene()

        graph = yield from pg.show_builder(app, builder)
        outputs = children(builder, "kernel_Output")
        inputs = [n for n in children(builder, "kernel_GraphInput") if n.getLabel() == "Input0"]
        gt.require(len(outputs) == 1 and len(inputs) == 1, "the graph holds Input0 and an Output")
        output, context = outputs[0], inputs[0]
        others = [n for n in children(builder, "kernel_GraphInput") if n.getLabel() != "Input0"]
        noise = sg.create(app, "kernel_Noise", 0, 0, builder)
        multiply = sg.create(app, "kernel_Multiply", 0, 0, builder)
        parameter = sg.create(app, "kernel_Parameter", 0, 0, builder)
        noise.getParam("signature").set("vector_to_vector")
        multiply.getParam("signature").set("vector_float")
        parameter.getParam("type").set("float")
        parameter.getParam("parameterName").setValue(PARAMETER)
        yield ("sleep", ds.SETTLE_MS)
        sg.connect(context, "P", noise, "position")
        sg.connect(noise, "value", multiply, "input1")
        gt.require(multiply.showPort("input2"), "show the Multiply's input2")
        sg.connect(parameter, "value", multiply, "input2")
        sg.connect(multiply, "product", output, "P")
        ds.param(parameter, "floatValue").setValue(AMPLITUDE)
        yield ("sleep", ds.SETTLE_MS)

        yield from ut.dock_in_right_pane(app, [builder.getScriptName(), builder.getLabel().replace(" ", "_")],
                                         lambda: sg.graph_of(builder))
        y = 0.0
        for node in (context, noise, multiply, output):
            node.setPosition(0, y)
            y += node.getSize()[1] + GAP
        parameter.setPosition(-parameter.getSize()[0] - SIDE_GAP, multiply.getPosition()[1])
        side_y = 0.0
        for node in others:
            node.setPosition(-node.getSize()[0] - SIDE_GAP, side_y)
            side_y += node.getSize()[1] + GAP
        yield ("sleep", ds.SETTLE_MS)
        graph = sg.graph_of(builder)
        gt.require(graph is not None and graph.isVisible(), "the kernel graph is shown")
        ut.fit_nodes(graph, [context, noise, multiply, parameter, output] + others, MOST_ZOOM)
        QApplication.processEvents()
        if sg.show_root_graph(app) is not None:
            ds.fit_graph(app)
        yield from ut.show_scene()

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
