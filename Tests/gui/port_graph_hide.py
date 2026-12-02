"""A GUI test of hiding and showing single ports of a shader node inside a USD Material Builder. It
is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/hide GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_hide.py <AppImage or build/fast/App/Natron>'

A port's context menu hides an unconnected port; hiding a connected one is refused with a message
in the status bar and leaves it shown. The hidden port stays hidden in every fold, is hidden again
after the project is saved and loaded, and the node's context menu shows it again; undo and redo
follow.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
TEXTURE = "cycles_image_texture"
BSDF = "cycles_principled_bsdf"
HIDDEN = "roughness"
CONNECTED = "base_color"

try:
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def status_text():
        win = sg.main_window()
        return win.statusBar().currentMessage() if win is not None else ""

    def clear_status():
        win = sg.main_window()
        if win is not None:
            win.statusBar().clearMessage()

    def check_hidden(stage, graph, node, name, hidden):
        ports = list(node.getPorts())
        drawn = pg.names(graph, "input", name)
        if hidden:
            check(HIDDEN not in ports, "%s: %s is not a port (%r)" % (stage, HIDDEN, ports))
            check(HIDDEN not in drawn, "%s: %s is not drawn (%r)" % (stage, HIDDEN, drawn))
        else:
            check(HIDDEN in ports, "%s: %s is a port (%r)" % (stage, HIDDEN, ports))
            check(HIDDEN in drawn, "%s: %s is drawn (%r)" % (stage, HIDDEN, drawn))

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        builder_name = builder.getScriptName()
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        texture = sg.create(app, TEXTURE, -350, 0, builder)
        bsdf = sg.create(app, BSDF, 0, 0, builder)
        yield ("sleep", SETTLE_MS)
        sg.connect(texture, "color", bsdf, CONNECTED)
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        name = pg.full_name(builder, bsdf)
        pg.frame(graph, bsdf)
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        check_hidden("start", graph, bsdf, name, False)
        check(sg.input_source(bsdf, CONNECTED) == texture.getScriptName(), "%s starts connected" % CONNECTED)

        gt.section("hide an unconnected port")
        port = pg.item_named(graph, "input", name, HIDDEN)
        require(port is not None, "%s has a port item" % HIDDEN)
        found = yield from pg.context_menu_choose(graph, pg.view_point(graph, port), None, "hidePort")
        check(found, "the port's context menu has Hide Port")
        yield ("sleep", SETTLE_MS)
        check_hidden("hidden", graph, bsdf, name, True)
        gt.shot("port_graph_hide_hidden.png")

        gt.section("hide a connected port")
        clear_status()
        port = pg.item_named(graph, "input", name, CONNECTED)
        require(port is not None, "%s has a port item" % CONNECTED)
        found = yield from pg.context_menu_choose(graph, pg.view_point(graph, port), None, "hidePort")
        check(found, "the connected port's context menu has Hide Port")
        yield ("sleep", SETTLE_MS)
        check(CONNECTED in list(bsdf.getPorts()), "the connected port is still a port")
        check(CONNECTED in pg.names(graph, "input", name), "the connected port is still drawn")
        check(sg.input_source(bsdf, CONNECTED) == texture.getScriptName(), "the connection is kept")
        message = status_text()
        check("connected" in message.lower(), "the status bar says why (%r)" % message)

        gt.section("folds keep it hidden")
        ok = yield from sg.focus_graph(graph)
        for fold in ("header", "connected", "all"):
            bsdf.getParam("portFold").setValue(pg.FOLDS.index(fold))
            QApplication.processEvents()
            yield ("sleep", SETTLE_MS)
            check(HIDDEN not in pg.names(graph, "input", name), "%s fold: %s stays hidden" % (fold, HIDDEN))
            check(HIDDEN not in list(bsdf.getPorts()), "%s fold: %s is still not a port" % (fold, HIDDEN))

        gt.section("save and load")
        path = os.path.join(gt.OUT, "port_graph_hide.ntpz")
        bsdf_name = bsdf.getScriptName()
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        bsdf = builder.getNode(bsdf_name)
        require(bsdf is not None, "the BSDF is back")
        graph = yield from pg.show_builder(host, builder)
        yield ("sleep", SETTLE_MS)
        pg.frame(graph, bsdf)
        check_hidden("reload", graph, bsdf, name, True)
        check(CONNECTED in list(bsdf.getPorts()), "%s is still a port after loading" % CONNECTED)

        gt.section("show it again")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the reloaded graph's window is active")
        body = pg.items(graph, "body", name, visible_only=False)
        require(bool(body), "the BSDF has a body item")
        found = yield from pg.context_menu_choose(graph, pg.view_point(graph, body[0]), "showPort", "showPort_" + HIDDEN)
        check(found, "the node's context menu lists %s under Show Port" % HIDDEN)
        yield ("sleep", SETTLE_MS)
        check_hidden("shown", graph, bsdf, name, False)
        gt.shot("port_graph_hide_shown.png")

        gt.section("undo and redo")
        text = pg.trigger_edit("undo")
        yield ("sleep", SETTLE_MS)
        check("Port" in text, "the undo names the port (%r)" % text)
        check_hidden("undo", graph, bsdf, name, True)
        pg.trigger_edit("redo")
        yield ("sleep", SETTLE_MS)
        check_hidden("redo", graph, bsdf, name, False)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
