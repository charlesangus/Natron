"""A GUI test of Groups in a USDMaterialBuilder's graph. It is driven by Tests/gui/run-gui-test.sh
(1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1079-gui/group GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_group.py <AppImage or build/fast/App/Natron>'

The builder's Tab menu lists Group and not Group Input or Group Output; the Group's own Tab menu
lists Group Input, Group Output and Group and no builder. A Group made from the Tab menu has a
Group Input and a Group Output, which a script types, names and wires around a Cycles Principled
BSDF: the Group Input takes the colour type from the Principled BSDF's base colour, the Group
Output the closure type from its BSDF. The Group shows the input's value on its panel, a value
edited there reaches the stage, and the stage holds the Group as a NodeGraph holding the shader,
with the material's surface reading the NodeGraph's output. A Group made in the Group nests.
Saving and reloading the project keeps the structure, the panel value and the authored NodeGraph.

Shots: shader_group_outer.png (the builder's network) and shader_group_inside.png (inside the Group).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 10.0
GROUP = "ShaderGroup"
GROUP_INPUT = "ShaderGroupInput"
GROUP_OUTPUT = "ShaderGroupOutput"
SHADER_OUTPUT = "ShaderOutput"
PRINCIPLED = "cycles_principled_bsdf"
TERMINAL = "cycles_surface"
INPUT_NAME = "tint"
OUTPUT_NAME = "shader"
TINT = (0.3, 0.5, 0.7)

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

    def children(collection, plugin_id):
        return [n for n in collection.getChildren() if n.getPluginID() == plugin_id]

    def tab_menu_ids(view):
        popup, line_edit, list_view = yield from sg.open_tab_menu(view)
        require(popup is not None, "Tab opens the menu")
        ids = sg.listed_plugin_ids(tabtabtab_natron)
        sg.close_tab_menu(popup)
        yield ("sleep", SETTLE_MS)
        return ids

    def create_from_tab_menu(view, collection, text, plugin_id):
        """Chooses text in the Tab menu over view and returns the node of plugin_id it made in collection."""
        before = set(n.getScriptName() for n in children(collection, plugin_id))
        popup, line_edit, list_view = yield from sg.open_tab_menu(view)
        require(popup is not None, "Tab opens the menu for " + text)
        line_edit.setText(text)
        yield ("sleep", SETTLE_MS)
        sg.key_click(sg.visible_popup().findChildren(sg.QLineEdit)[0], Qt.Key_Return)
        popup = None
        line_edit = None
        list_view = None
        ok = yield ("until", lambda: sg.visible_popup() is None, POLL_TIMEOUT_S)
        check(ok, "the Tab menu closes after choosing " + text)
        yield ("sleep", SETTLE_MS)
        made = [n for n in children(collection, plugin_id) if n.getScriptName() not in before]
        require(len(made) == 1, "the Tab menu made one %s for %r (%d)" % (plugin_id, text, len(made)))
        return made[0]

    def option_text(node):
        choice = node.getParam("type")
        return str(choice.getOption(choice.getValue()))

    def choose_type(node, name):
        """Picks the Cycles entry of the Type knob that is called name."""
        choice = node.getParam("type")
        for i in range(choice.getNumOptions()):
            text = str(choice.getOption(i))
            if text.startswith(name + " (") and "Cycles" in text:
                choice.setValue(i)
                return text
        require(False, "the Type knob has a Cycles %s entry" % name)

    def dive(graph, name):
        title = pg.items(graph, "title", name)
        require(bool(title), "%s draws a title" % name)
        local = QPointF(pg.view_point(graph, title[0]))
        event = QMouseEvent(QEvent.MouseButtonDblClick, local, graph.viewport().mapToGlobal(local), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()

    def material_stage(host, builder_name, number):
        """Flattens the builder to a .usda through a probe USDWrite and opens it with pxr."""
        from pxr import Usd
        probe = sg.create(host, "USDWrite", 4000, 4400 + 200 * number)
        probe.getParam("exportMode").setValue(2)
        path = os.path.join(os.path.abspath(gt.OUT), "shader_group_probe%d.usda" % number)
        if os.path.exists(path):
            os.remove(path)
        probe.getParam("filename").setValue(path)
        require(probe.connectInput(0, host.getNode(builder_name)), "connect the probe writer to the builder")
        host.renderBlocking(probe, 1, 1)
        require(os.path.isfile(path), "the probe writer wrote " + path)
        return Usd.Stage.Open(path)

    def check_stage(stage, group_script, shader_script, when):
        from pxr import UsdShade
        materials = [UsdShade.Material(p) for p in stage.Traverse() if p.IsA(UsdShade.Material)]
        require(len(materials) == 1, "%s, the stage holds one material (%d)" % (when, len(materials)))
        material = materials[0]
        graph_path = material.GetPath().AppendPath("cycles/" + group_script)
        prim = stage.GetPrimAtPath(graph_path)
        require(bool(prim), "%s, the stage holds %s" % (when, graph_path))
        check(prim.GetTypeName() == "NodeGraph", "%s, the Group is a NodeGraph (%s)" % (when, prim.GetTypeName()))
        graph = UsdShade.NodeGraph(prim)
        tint = graph.GetInput(INPUT_NAME)
        check(bool(tint), "%s, the NodeGraph has the input %s" % (when, INPUT_NAME))
        value = tint.Get() if tint else None
        check(value is not None and all(abs(value[i] - TINT[i]) < 1e-4 for i in range(3)),
              "%s, the NodeGraph's input holds the panel's value (%r)" % (when, value))
        out = graph.GetOutput(OUTPUT_NAME)
        check(bool(out), "%s, the NodeGraph has the output %s" % (when, OUTPUT_NAME))
        shader_path = graph_path.AppendChild(shader_script)
        shader_prim = stage.GetPrimAtPath(shader_path)
        check(bool(shader_prim) and shader_prim.GetTypeName() == "Shader", "%s, the Principled BSDF is a shader inside the NodeGraph" % when)
        sources = out.GetAttr().GetConnections() if out else []
        check(any(s.GetPrimPath() == shader_path for s in sources), "%s, the output reads the shader (%r)" % (when, sources))
        base = UsdShade.Shader(shader_prim).GetInput("base_color") if shader_prim else None
        wired = base.GetAttr().GetConnections() if base else []
        check(graph_path.AppendProperty("inputs:" + INPUT_NAME) in wired,
              "%s, the shader's base colour reads the NodeGraph's input (%r)" % (when, wired))
        # Cycles wires the terminal to the inner shader output, so match the NodeGraph's subtree.
        reads = [o for o in material.GetOutputs() if any(s.GetPrimPath() == graph_path or s.GetPrimPath().HasPrefix(graph_path) for s in o.GetAttr().GetConnections())]
        check(bool(reads), "%s, a material output reads the NodeGraph or a shader inside it" % when)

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
        output_node = children(builder, SHADER_OUTPUT)
        require(len(output_node) == 1, "the builder has its Output node")
        output_node = output_node[0]
        output_node.setPosition(900, 0)

        ids = yield from tab_menu_ids(graph)
        check(GROUP in ids, "the builder's Tab menu lists Group")
        check(GROUP_INPUT not in ids and GROUP_OUTPUT not in ids, "the builder's Tab menu lists no Group Input or Group Output")

        group = yield from create_from_tab_menu(graph, builder, "Group", GROUP)
        group.setPosition(400, 0)
        group_script = group.getScriptName()
        inputs = children(group, GROUP_INPUT)
        outputs = children(group, GROUP_OUTPUT)
        require(len(inputs) == 1 and len(outputs) == 1, "a new Group has one Group Input and one Group Output")
        group_input, group_output = inputs[0], outputs[0]
        group_input.setPosition(0, 0)
        group_output.setPosition(700, 200)

        gt.section("wire inside")
        shader = sg.create(app, PRINCIPLED, 350, 0, group)
        shader_script = shader.getScriptName()
        yield ("sleep", SETTLE_MS)
        group_output.disconnectInput(0)
        sg.connect(group_input, "value", shader, "base_color")
        sg.connect(shader, "BSDF", group_output, "value")
        yield ("sleep", SETTLE_MS)
        input_type = option_text(group_input)
        output_type = option_text(group_output)
        check(input_type.startswith("color"), "the Group Input takes the colour type from its first connection (%s)" % input_type)
        check(output_type.startswith("closure"), "the Group Output takes the closure type from its first connection (%s)" % output_type)
        if not input_type.startswith("color"):
            choose_type(group_input, "color")
        if not output_type.startswith("closure"):
            choose_type(group_output, "closure")
        group_input.getParam("portName").setValue(INPUT_NAME)
        group_output.getParam("portName").setValue(OUTPUT_NAME)
        yield ("sleep", SETTLE_MS)
        sg.connect(group, OUTPUT_NAME, output_node, TERMINAL)
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(output_node, TERMINAL) == group_script, "the Group feeds the Output node's %s" % TERMINAL)

        gt.section("panel value")
        tint = group.getParam(INPUT_NAME)
        check(tint is not None, "the Group's panel has the control %s" % INPUT_NAME)
        tint.set(TINT[0], TINT[1], TINT[2], 1.0)
        yield ("sleep", SETTLE_MS)

        gt.section("nesting")
        graph = sg.graph_of(builder)
        dive(graph, pg.full_name(builder, group))
        ok = yield ("until", lambda: sg.graph_of(group) is not None, POLL_TIMEOUT_S)
        require(ok, "Shift and double-click on the Group opens its graph")
        inner = sg.graph_of(group)
        require(sg.show_view(app, inner), "the Group's graph is shown")
        ids = yield from tab_menu_ids(inner)
        check(GROUP_INPUT in ids and GROUP_OUTPUT in ids and GROUP in ids, "the Group's Tab menu lists Group Input, Group Output and Group")
        check(sg.BUILDER not in ids, "the Group's Tab menu lists no builder")
        # The Tab menu wires a new node to the selected one, which would put the nested Group
        # between the Principled BSDF and the Group Output.
        app.clearSelection(group)
        QApplication.processEvents()
        nested =yield from create_from_tab_menu(inner, group, "Group", GROUP)
        nested.setPosition(350, 300)
        nested_script = nested.getScriptName()
        check(len(children(nested, GROUP_INPUT)) == 1 and len(children(nested, GROUP_OUTPUT)) == 1,
              "a Group made in a Group has its own Group Input and Group Output")
        check(sg.input_source(group_output, "value") == shader_script,
              "the Group Output still reads the Principled BSDF after the nested Group is made (%s)" % sg.input_source(group_output, "value"))
        yield ("sleep", SETTLE_MS)
        inner.centerOn(QPointF(450, 150))
        QApplication.processEvents()
        gt.shot("shader_group_inside.png")

        sg.show_graph_tab(app, builder.getLabel())
        graph = sg.graph_of(builder)
        require(sg.show_view(app, graph), "the builder's graph is shown")
        graph.centerOn(QPointF(450, 50))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.shot("shader_group_outer.png")

        gt.section("authored stage")
        stage = material_stage(app, builder_name, 1)
        check_stage(stage, group_script, shader_script, "built")

        gt.section("save and reload")
        path = os.path.join(os.path.abspath(gt.OUT), "shader_group.ntpz")
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        group = host.getNode("%s.%s" % (builder_name, group_script))
        require(group is not None, "the Group is back after reloading")
        check(len(children(group, GROUP_INPUT)) == 1 and len(children(group, GROUP_OUTPUT)) == 1,
              "the reloaded Group has its Group Input and Group Output")
        check(len(children(group, PRINCIPLED)) == 1, "the reloaded Group has its Principled BSDF")
        check(host.getNode("%s.%s.%s" % (builder_name, group_script, nested_script)) is not None, "the nested Group is back")
        tint = group.getParam(INPUT_NAME)
        check(tint is not None, "the reloaded Group's panel has the control %s" % INPUT_NAME)
        if tint is not None:
            check(all(abs(tint.getValue(i) - TINT[i]) < 1e-4 for i in range(3)), "the reloaded control holds its value")
        output_node = children(builder, SHADER_OUTPUT)[0]
        check(sg.input_source(output_node, TERMINAL) == group_script, "the reloaded Output node's %s reads the Group" % TERMINAL)
        stage = material_stage(host, builder_name, 2)
        check_stage(stage, group_script, shader_script, "reloaded")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
