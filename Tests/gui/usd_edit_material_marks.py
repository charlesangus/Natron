"""A GUI test of the marks Check Renderer puts on a material builder's graph. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1080-gui/marks GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/usd_edit_material_marks.py <AppImage or build/fast/App/Natron>'

A USDMaterialBuilder holds a MaterialX surface fed by a Group. The Group holds a mix BSDF of a
dielectric and an Oren-Nayar diffuse, whose normal reads a heighttonormal. Choosing MoonRay marks
the mix and the heighttonormal with a warning whose text is the reason, marks the Group with a
summary of them, and shows the count on the builder's panel. Wiring the Output node to an OpenPBR
surface clears every mark and the count; wiring it back marks them again; None clears them all.

Shots: usd_edit_material_marks_outer.png (the builder's network) and
usd_edit_material_marks_inside.png (inside the Group).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 600
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 15.0
SCREEN_SIZE = (1920, 1080)
GROUP = "ShaderGroup"
SHADER_OUTPUT = "ShaderOutput"
TERMINAL = "mtlx_surface"
CHECK_RENDERER = "checkRenderer"
CHECK_RESULT = "checkRendererResult"
TYPE_PARAM = "nodeType"
GROUP_PORT = "shader"

try:
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication

    import NatronEngine
    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def children(collection, plugin_id):
        return [n for n in collection.getChildren() if n.getPluginID() == plugin_id]

    def message(node):
        return str(node.getPersistentMessage() or "")

    def set_type(node, type_name):
        param = node.getParam(TYPE_PARAM)
        require(param is not None, "%s has a Type" % node.getScriptName())
        for i in range(param.getNumOptions()):
            if str(param.getOption(i)) == type_name:
                param.setValue(i)
                return
        require(False, "%s has a %s type" % (node.getScriptName(), type_name))

    def choose_renderer(builder, wanted):
        """Picks the Check Renderer entry whose text is wanted, ignoring case."""
        param = builder.getParam(CHECK_RENDERER)
        require(param is not None, "the builder has Check Renderer")
        options = [str(param.getOption(i)) for i in range(param.getNumOptions())]
        matches = [i for i, text in enumerate(options) if text.lower() == wanted.lower()]
        require(len(matches) == 1, "Check Renderer lists %s (%r)" % (wanted, options))
        param.setValue(matches[0])

    def dive(graph, name):
        title = pg.items(graph, "title", name)
        require(bool(title), "%s draws a title" % name)
        local = QPointF(pg.view_point(graph, title[0]))
        event = QMouseEvent(QEvent.MouseButtonDblClick, local, graph.viewport().mapToGlobal(local), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()

    def marked(nodes):
        return [n.getScriptName() for n in nodes if message(n)]

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        size = QGuiApplication.primaryScreen().size()
        check((size.width(), size.height()) == SCREEN_SIZE, "the screen is %dx%d (got %dx%d)"
              % (SCREEN_SIZE + (size.width(), size.height())))

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        output = children(builder, SHADER_OUTPUT)
        require(len(output) == 1, "the builder has its Output node")
        output = output[0]
        output.setPosition(1100, 0)

        group = sg.create(app, GROUP, 500, 0, builder)
        group_script = group.getScriptName()
        group_output = children(group, "ShaderGroupOutput")
        require(len(group_output) == 1, "a new Group has a Group Output")
        group_output = group_output[0]
        group_output.setPosition(700, 100)
        group_output.disconnectInput(0)

        mix = sg.create(app, "mtlx_mix", 350, 100, group)
        set_type(mix, "bsdf")
        glossy = sg.create(app, "mtlx_dielectric_bsdf", 100, 0, group)
        diffuse = sg.create(app, "mtlx_oren_nayar_diffuse_bsdf", 100, 200, group)
        height = sg.create(app, "mtlx_heighttonormal", -150, 300, group)
        set_type(height, "vector3")
        yield ("sleep", SETTLE_MS)
        sg.connect(glossy, "out", mix, "fg")
        sg.connect(diffuse, "out", mix, "bg")
        sg.connect(height, "out", diffuse, "normal")
        sg.connect(mix, "out", group_output, "value")
        group_output.getParam("portName").setValue(GROUP_PORT)
        yield ("sleep", SETTLE_MS)

        surface = sg.create(app, "mtlx_surface", 800, 0, builder)
        sg.connect(group, GROUP_PORT, surface, "bsdf")
        sg.connect(surface, "out", output, TERMINAL)
        openpbr = sg.create(app, "mtlx_open_pbr_surface", 800, 400, builder)
        yield ("sleep", SETTLE_MS)
        inner = [mix, glossy, diffuse, height]
        everything = inner + [group]
        check(not marked(everything), "nothing is marked while Check Renderer is None (%r)" % marked(everything))

        gt.section("moonray")
        choose_renderer(builder, "moonray")
        ok = yield ("until", lambda: bool(message(mix)) and bool(message(height)) and bool(message(group)), POLL_TIMEOUT_S)
        check(ok, "choosing MoonRay marks the mix, the heighttonormal and the Group (%r)" % marked(everything))
        check(mix.getPersistentMessageType() == NatronEngine.Natron.MessageTypeEnum.eMessageTypeWarning,
              "the mix's mark is a warning (%r)" % message(mix))
        check(bool(message(mix)) and message(mix) != message(height), "each node's mark gives its own reason")
        check(mix.getLabel() in message(group) and height.getLabel() in message(group),
              "the Group's mark summarises the marked nodes inside it (%r)" % message(group))
        result = str(builder.getParam(CHECK_RESULT).getValue())
        check(result.startswith("2 shaders cannot be rendered by") or result.split(" ")[0].isdigit(),
              "the panel counts them (%r)" % result)
        check(not message(surface), "the surface node is not marked (%r)" % message(surface))

        sg.show_graph_tab(app, builder.getLabel())
        outer = sg.graph_of(builder)
        require(sg.show_view(app, outer), "the builder's graph is shown")
        outer.centerOn(QPointF(650, 150))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_marks_outer.png")

        dive(outer, pg.full_name(builder, group))
        ok = yield ("until", lambda: sg.graph_of(group) is not None, POLL_TIMEOUT_S)
        require(ok, "Shift and double-click on the Group opens its graph")
        inside = sg.graph_of(group)
        require(sg.show_view(app, inside), "the Group's graph is shown")
        inside.centerOn(QPointF(300, 150))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_marks_inside.png")

        gt.section("rewire")
        sg.show_graph_tab(app, builder.getLabel())
        # connectInput() refuses an input that is already connected.
        output.disconnectInput(sg.input_index(output, TERMINAL))
        sg.connect(openpbr, "out", output, TERMINAL)
        ok = yield ("until", lambda: not marked(everything), POLL_TIMEOUT_S)
        check(ok, "wiring the Output to an OpenPBR surface clears every mark (%r)" % marked(everything))
        result = str(builder.getParam(CHECK_RESULT).getValue())
        check(result == "", "and the count (%r)" % result)

        output.disconnectInput(sg.input_index(output, TERMINAL))
        sg.connect(surface, "out", output, TERMINAL)
        ok = yield ("until", lambda: bool(message(mix)) and bool(message(height)) and bool(message(group)), POLL_TIMEOUT_S)
        check(ok, "wiring the Output back marks them again (%r)" % marked(everything))

        gt.section("none")
        choose_renderer(builder, "None")
        ok = yield ("until", lambda: not marked(everything), POLL_TIMEOUT_S)
        check(ok, "None clears every mark (%r)" % marked(everything))
        result = str(builder.getParam(CHECK_RESULT).getValue())
        check(result == "", "and the count (%r)" % result)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
