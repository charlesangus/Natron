"""A GUI test of folding the ports of shader nodes inside a USD Material Builder. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/fold GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_fold.py <AppImage or build/fast/App/Natron>'

A material with more default ports than fit starts showing its connected ports only, a smaller one
all of them. The header's fold button steps a Principled BSDF from all ports to the connected
ones, which a new connection adds to, to the header alone and back, every connection's pipe
ending on its port or on the header; the graph's context menu sets the fold too, the Edit menu
undoes it, and the fold comes back when the project is saved and loaded.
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
LARGE = "DwaMixMaterial"
SMALL = "DwaBaseMaterial"
ONE = ("base_color",)
BOTH = ("base_color", "alpha")

try:
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def fold_of(node):
        return pg.FOLDS[node.getParam("portFold").getValue()]

    def button_state(graph, name):
        found = pg.items(graph, "fold", name)
        return found[0].data(1) if found else None

    def check_pipes(stage, graph, node, name, attributes):
        """Checks that the pipe into each of attributes is drawn and ends on its port, or on the
        header's left side when the port is not drawn."""
        body = pg.items(graph, "body", name, visible_only=False)
        rect = body[0].sceneBoundingRect() if body else None
        for attribute in attributes:
            end = pg.pipe_end(graph, node, attribute)
            port = pg.item_named(graph, "input", name, attribute)
            if port is not None:
                ok = end is not None and pg.near(end, port.scenePos())
                where = "on its port at %r" % port.scenePos()
            else:
                ok = (end is not None and rect is not None and abs(end.x() - rect.left()) <= pg.PIPE_TOLERANCE
                      and rect.top() <= end.y() <= rect.bottom())
                where = "on the header's left side (body %r)" % rect
            check(ok, "%s: the %s pipe is drawn and ends %s (end %r)" % (stage, attribute, where, end))

    def check_fold(stage, graph, node, name, fold, inputs=None, pipes=()):
        check(fold_of(node) == fold, "%s: portFold is %s (got %s)" % (stage, fold, fold_of(node)))
        check(button_state(graph, name) == fold, "%s: the fold button shows %s (got %r)" % (stage, fold, button_state(graph, name)))
        drawn = pg.names(graph, "input", name)
        outputs = pg.names(graph, "output", name)
        if inputs is not None:
            check(sorted(drawn) == sorted(inputs), "%s: the drawn inputs are %r (got %r)" % (stage, inputs, drawn))
        if fold == "header":
            check(not drawn and not outputs and not pg.names(graph, "group", name),
                  "%s: the header only draws no ports or groups (%r, %r)" % (stage, drawn, outputs))
        else:
            check(bool(outputs), "%s: the outputs are drawn (%r)" % (stage, outputs))
        check_pipes(stage, graph, node, name, pipes)

    def click_fold(graph, name):
        found = pg.items(graph, "fold", name)
        require(bool(found), "%s has a fold button" % name)
        pg.click(graph, pg.view_point(graph, found[0]))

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
        large = sg.create(app, LARGE, 0, 900, builder)
        small = sg.create(app, SMALL, 500, 900, builder)
        yield ("sleep", SETTLE_MS)
        sg.connect(texture, "color", bsdf, "base_color")
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        name = pg.full_name(builder, bsdf)

        gt.section("default fold")
        report("NOTE %s shows %d ports, %s %d" % (LARGE, len(list(large.getPorts())), SMALL, len(list(small.getPorts()))))
        check_fold("large material", graph, large, pg.full_name(builder, large), "connected", inputs=[])
        check_fold("small material", graph, small, pg.full_name(builder, small), "all")
        check_fold("principled", graph, bsdf, name, "all", pipes=ONE)
        pg.frame(graph, large)
        gt.shot("port_graph_fold_default.png")

        gt.section("fold button")
        pg.frame(graph, bsdf)
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        all_h = bsdf.getSize()[1]
        all_w = bsdf.getSize()[0]
        click_fold(graph, name)
        yield ("sleep", SETTLE_MS)
        check_fold("one click", graph, bsdf, name, "connected", inputs=["base_color"], pipes=ONE)
        check(bsdf.getSize()[0] == all_w, "folding keeps the node's width (%r -> %r)" % (all_w, bsdf.getSize()[0]))
        gt.shot("port_graph_fold_connected.png")
        sg.connect(texture, "alpha", bsdf, "alpha")
        yield ("sleep", SETTLE_MS)
        check_fold("new connection", graph, bsdf, name, "connected", inputs=["base_color", "alpha"], pipes=BOTH)
        click_fold(graph, name)
        yield ("sleep", SETTLE_MS)
        check_fold("two clicks", graph, bsdf, name, "header", pipes=BOTH)
        check(bsdf.getSize()[1] < all_h, "the header only is shorter (%r -> %r)" % (all_h, bsdf.getSize()[1]))
        check(sg.input_source(bsdf, "base_color") == texture.getScriptName(), "the header only keeps the connections")
        gt.shot("port_graph_fold_header.png")
        click_fold(graph, name)
        yield ("sleep", SETTLE_MS)
        check_fold("three clicks", graph, bsdf, name, "all", pipes=BOTH)
        check(bsdf.getSize()[1] == all_h, "all ports bring the height back (%r -> %r)" % (all_h, bsdf.getSize()[1]))

        gt.section("context menu and undo")
        body = pg.items(graph, "body", name, visible_only=False)
        require(bool(body), "the BSDF has a body item")
        found = yield from pg.context_menu_choose(graph, pg.view_point(graph, body[0]), "portFold", "portFoldHeader")
        check(found, "the context menu has Port Fold > Show Header Only")
        yield ("sleep", SETTLE_MS)
        check_fold("menu", graph, bsdf, name, "header", pipes=BOTH)
        text = pg.trigger_edit("undo")
        yield ("sleep", SETTLE_MS)
        check("Header" in text, "the undo names the fold (%r)" % text)
        check_fold("undo", graph, bsdf, name, "all", pipes=BOTH)
        pg.trigger_edit("redo")
        yield ("sleep", SETTLE_MS)
        check_fold("redo", graph, bsdf, name, "header", pipes=BOTH)

        gt.section("save and load")
        large.getParam("portFold").setValue(0)
        QApplication.processEvents()
        path = os.path.join(gt.OUT, "port_graph_fold.ntpz")
        bsdf_name, large_name = bsdf.getScriptName(), large.getScriptName()
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        bsdf = builder.getNode(bsdf_name)
        large = builder.getNode(large_name)
        require(bsdf is not None and large is not None, "the shader nodes are back")
        graph = yield from pg.show_builder(host, builder)
        yield ("sleep", SETTLE_MS)
        pg.frame(graph, bsdf)
        check_fold("reload", graph, bsdf, name, "header", pipes=BOTH)
        check_fold("reloaded large material", graph, large, pg.full_name(builder, large), "all")
        gt.shot("port_graph_fold_reloaded.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
