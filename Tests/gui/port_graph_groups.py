"""A GUI test of the port groups of a shader node inside a USD Material Builder. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/groups GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_groups.py <AppImage or build/fast/App/Natron>'

A Principled BSDF lists its ports under one group row per knob page, in page order, while a math
node, whose ports share one page, has no group rows. A click on the Base row collapses it: its
ports go and the texture's connection stays, its pipe ending on the row. The Edit menu undoes
and redoes the collapse, and the collapse comes back when the project is saved and loaded.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
TEXTURE = "cycles_image_texture"
MATH = "cycles_math"
BSDF = "cycles_principled_bsdf"
GROUP = "Base"
BASE_PORTS = ("base_color", "metallic", "roughness", "ior", "alpha", "normal")

try:
    import json

    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def page_order(plugin_id):
        with open(os.path.join(sg.MANIFEST_DIR, "cycles_layout.json")) as f:
            entry = json.load(f)["nodes"].get(plugin_id, {})
        return [group["name"] for group in entry.get("groups", [])]

    def collapsed(node):
        return [page for page in node.getParam("collapsedGroups").getValue().split("\n") if page]

    def group_state(graph, name, page):
        item = pg.item_named(graph, "group", name, page)
        return item.data(9) if item is not None else None

    def check_collapsed(stage, graph, bsdf, name, texture):
        check(collapsed(bsdf) == [GROUP], "%s: collapsedGroups is %r (got %r)" % (stage, [GROUP], collapsed(bsdf)))
        check(group_state(graph, name, GROUP) == "collapsed",
              "%s: the %s row is collapsed (got %r)" % (stage, GROUP, group_state(graph, name, GROUP)))
        drawn = pg.names(graph, "input", name)
        check(not any(port in drawn for port in BASE_PORTS), "%s: no %s port is drawn (%r)" % (stage, GROUP, drawn))
        check(sg.input_source(bsdf, "base_color") == texture.getScriptName(),
              "%s: base_color keeps its connection" % stage)
        row = pg.item_named(graph, "group", name, GROUP)
        end = pg.pipe_end(graph, bsdf, "base_color")
        check(end is not None and row is not None and pg.near(end, row.scenePos()),
              "%s: the base_color pipe ends on the %s row (end %r, row %r)" % (stage, GROUP, end, row.scenePos() if row is not None else None))
        tip = row.toolTip() if row is not None else None
        report("NOTE %s: %s row tool tip %r" % (stage, GROUP, tip))

    def check_expanded(stage, graph, bsdf, name):
        check(not collapsed(bsdf), "%s: no group is collapsed (got %r)" % (stage, collapsed(bsdf)))
        check(group_state(graph, name, GROUP) == "expanded",
              "%s: the %s row is expanded (got %r)" % (stage, GROUP, group_state(graph, name, GROUP)))
        drawn = pg.names(graph, "input", name)
        check("base_color" in drawn, "%s: base_color is drawn again (%r)" % (stage, drawn))
        port = pg.item_named(graph, "input", name, "base_color")
        end = pg.pipe_end(graph, bsdf, "base_color")
        check(end is not None and port is not None and pg.near(end, port.scenePos()),
              "%s: the base_color pipe ends on its port (end %r, port %r)" % (stage, end, port.scenePos() if port is not None else None))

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
        math = sg.create(app, MATH, -350, 300, builder)
        bsdf = sg.create(app, BSDF, 0, 0, builder)
        yield ("sleep", SETTLE_MS)
        sg.connect(texture, "color", bsdf, "base_color")
        yield ("sleep", SETTLE_MS)
        name = pg.full_name(builder, bsdf)
        graph = sg.graph_of(builder)
        pg.frame(graph, bsdf)

        gt.section("group rows")
        rows = pg.names(graph, "group", name)
        pages = page_order(BSDF)
        report("NOTE group rows %r, pages %r" % (rows, pages))
        check(len(rows) >= 2, "the BSDF has a row per page (got %r)" % rows)
        check(rows == [page for page in pages if page in rows], "the rows follow the knob pages' order (%r)" % rows)
        check(rows and rows[0] == GROUP, "the first row is %s (got %r)" % (GROUP, rows))
        check(not pg.items(graph, "group", pg.full_name(builder, math)), "a math node, on one page, has no group rows")
        ys = [item.scenePos().y() for item in pg.items(graph, "group", name)]
        port_ys = [item.scenePos().y() for item in pg.items(graph, "input", name)]
        check(not set(round(y) for y in ys) & set(round(y) for y in port_ys), "group rows and ports take rows of their own")
        gt.shot("port_graph_groups_expanded.png")

        gt.section("collapse")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        row = pg.item_named(graph, "group", name, GROUP)
        require(row is not None, "the BSDF has a %s row" % GROUP)
        before_h = bsdf.getSize()[1]
        pg.click(graph, pg.view_point(graph, row))
        yield ("sleep", SETTLE_MS)
        check_collapsed("click", graph, bsdf, name, texture)
        check(bsdf.getSize()[1] < before_h, "the node gets shorter (%r -> %r)" % (before_h, bsdf.getSize()[1]))
        gt.shot("port_graph_groups_collapsed.png")

        gt.section("undo and redo")
        text = pg.trigger_edit("undo")
        report("NOTE %s" % text)
        yield ("sleep", SETTLE_MS)
        check(GROUP in text, "the undo names the group (%r)" % text)
        check_expanded("undo", graph, bsdf, name)
        pg.trigger_edit("redo")
        yield ("sleep", SETTLE_MS)
        check_collapsed("redo", graph, bsdf, name, texture)

        gt.section("save and load")
        path = os.path.join(gt.OUT, "port_graph_groups.ntpz")
        bsdf_name, texture_name = bsdf.getScriptName(), texture.getScriptName()
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        bsdf = builder.getNode(bsdf_name)
        texture = builder.getNode(texture_name)
        require(bsdf is not None and texture is not None, "the shader nodes are back")
        graph = yield from pg.show_builder(host, builder)
        yield ("sleep", SETTLE_MS)
        pg.frame(graph, bsdf)
        check_collapsed("reload", graph, bsdf, name, texture)
        gt.shot("port_graph_groups_reloaded.png")

        gt.section("expand")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        row = pg.item_named(graph, "group", name, GROUP)
        require(row is not None, "the reloaded BSDF has a %s row" % GROUP)
        pg.click(graph, pg.view_point(graph, row))
        yield ("sleep", SETTLE_MS)
        check_expanded("click again", graph, bsdf, name)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
