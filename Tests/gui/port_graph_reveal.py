"""A GUI test of dragging a pipe onto a folded shader node inside a USD Material Builder. It is
driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/reveal GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_reveal.py <AppImage or build/fast/App/Natron>'

A texture's colour output dragged over a BSDF folded to its header lists the BSDF's ports that can
take it, each with a halo; dropped on base colour, it connects and the BSDF folds back. A pipe
carried over a BSDF folded to its connected ports and away folds it back mid-drag, its
drawn ports keeping their halo or dimming. A BSDF input dragged over a texture
folded to its header lists the texture's outputs, and dropped on one connects to it.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
CONNECTED = 1
HEADER = 2
TEXTURE = "cycles_image_texture"
BSDF = "cycles_principled_bsdf"

try:
    from PySide6.QtCore import QPointF
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def body_centre(graph, name):
        body = pg.items(graph, "body", name, visible_only=False)
        require(bool(body), "%s has a body item" % name)
        return pg.view_point(graph, body[0])

    def port_point(graph, name, side, port):
        item = pg.item_named(graph, side, name, port)
        require(item is not None, "%s draws its %s port %s" % (name, side, port))
        point = pg.view_point(graph, item)
        require(graph.viewport().rect().contains(point.toPoint()), "%s.%s is in view (at %r)" % (name, port, point))
        return point

    def halos(graph, name, side):
        return {item.data(1): (item.data(3) or "") for item in pg.items(graph, side, name)}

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
        texture = sg.create(app, TEXTURE, -300, 0, builder)
        folded = sg.create(app, BSDF, 100, 0, builder)
        source = sg.create(app, TEXTURE, -300, 300, builder)
        open_bsdf = sg.create(app, BSDF, 100, 300, builder)
        folded.getParam("portFold").setValue(HEADER)
        source.getParam("portFold").setValue(HEADER)
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        graph.centerOn(QPointF(0, 220))
        QApplication.processEvents()
        tex_name = pg.full_name(builder, texture)
        folded_name = pg.full_name(builder, folded)
        source_name = pg.full_name(builder, source)
        open_name = pg.full_name(builder, open_bsdf)
        check(not pg.names(graph, "input", folded_name), "the folded BSDF draws no ports")
        check(not pg.names(graph, "output", source_name), "the folded texture draws no ports")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")

        gt.section("reveal inputs")
        start = port_point(graph, tex_name, "output", "color")
        over = body_centre(graph, folded_name)
        pg.press(graph, start)
        pg.move_to(graph, start, over)
        yield ("sleep", SETTLE_MS)
        lit = halos(graph, folded_name, "input")
        report("NOTE revealed %r" % lit)
        check("base_color" in lit, "mid-drag, base_color is listed (%r)" % sorted(lit))
        check(lit and all(h == "halo" for h in lit.values()), "every listed port has a halo (%r)" % lit)
        gt.shot("port_graph_reveal_inputs.png")
        target = port_point(graph, folded_name, "input", "base_color")
        pg.move_to(graph, over, target)
        pg.release(graph, target)
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(folded, "base_color") == texture.getScriptName(), "the drop connects base_color")
        check(not pg.names(graph, "input", folded_name), "after the drop the BSDF folds back (%r)" % pg.names(graph, "input", folded_name))
        check(folded.getParam("portFold").getValue() == HEADER, "the drop keeps the header fold")

        gt.section("carry past")
        folded.getParam("portFold").setValue(CONNECTED)
        yield ("sleep", SETTLE_MS)
        check(pg.names(graph, "input", folded_name) == ["base_color"], "the connected fold draws base_color (%r)" % pg.names(graph, "input", folded_name))
        start = port_point(graph, tex_name, "output", "alpha")
        over = body_centre(graph, folded_name)
        away = over + QPointF(0, -260)
        pg.press(graph, start)
        pg.move_to(graph, start, over)
        yield ("sleep", SETTLE_MS)
        check(bool(pg.names(graph, "input", folded_name)), "over the BSDF its ports are listed")
        pg.move_to(graph, over, away)
        yield ("sleep", SETTLE_MS)
        check(pg.names(graph, "input", folded_name) == ["base_color"], "carried away, the BSDF folds back mid-drag (%r)" % pg.names(graph, "input", folded_name))
        lit = dict(halos(graph, folded_name, "input"), **{"out:" + k: v for k, v in halos(graph, folded_name, "output").items()})
        check(lit and all(h in ("halo", "dimmed") for h in lit.values()), "folded back, its drawn ports keep the pipe highlights (%r)" % lit)
        pg.release(graph, away)
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(folded, "alpha") is None, "a drop on empty space connects nothing")

        gt.section("reveal outputs")
        start = port_point(graph, open_name, "input", "base_color")
        over = body_centre(graph, source_name)
        pg.press(graph, start)
        pg.move_to(graph, start, over)
        yield ("sleep", SETTLE_MS)
        outputs = halos(graph, source_name, "output")
        report("NOTE revealed outputs %r" % outputs)
        check("color" in outputs, "mid-drag, the texture's color output is listed (%r)" % sorted(outputs))
        gt.shot("port_graph_reveal_outputs.png")
        target = port_point(graph, source_name, "output", "color")
        pg.move_to(graph, over, target)
        pg.release(graph, target)
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(open_bsdf, "base_color") == source.getScriptName(), "the drop connects the output")
        check(open_bsdf.getOutputForInput("base_color") == "color", "base_color reads color")
        check(not pg.names(graph, "output", source_name), "after the drop the texture folds back")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
