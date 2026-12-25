"""A GUI test of dropping a pipe on empty space inside a USDMaterialBuilder. A Shift-drop of a
Cycles closure output opens the Tab menu filtered to the Cycles nodes that take a closure; the node
chosen lands at the drop point wired to its first compatible port, and one undo removes it and the
connection. A plain drop of a lifted connection on empty space disconnects it. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m516-gui/empty-drop GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/port_graph_empty_drop.py <AppImage or build/fast/App/Natron>'

Shot: port_graph_empty_drop_menu.png (the filtered menu).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
BSDF = "cycles_principled_bsdf"
BSDF_OUTPUT = "BSDF"
MIX = "cycles_mix_closure"
ADD = "cycles_add_closure"
MATH = "cycles_math"
BACKDROP = "Backdrop"
# How far from the drop point the new node may land, in scene units.
DROP_REACH = 120.0

try:
    import faulthandler

    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QCursor, QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg
    import tabtabtab_natron

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def shift_drag(graph, start, end):
        """Drags from start to end and releases with Shift held, the cursor left at end so the menu
        opens there."""
        pg.press(graph, start)
        pg.move_to(graph, start, end)
        QCursor.setPos(graph.viewport().mapToGlobal(QPointF(end).toPoint()))
        QApplication.processEvents()
        QApplication.sendEvent(graph.viewport(), QMouseEvent(
            QEvent.MouseButtonRelease, QPointF(end), graph.viewport().mapToGlobal(QPointF(end)), Qt.LeftButton, Qt.NoButton, Qt.ShiftModifier))
        QApplication.processEvents()

    def children_of(builder, plugin_id):
        return [n for n in builder.getChildren() if n.getPluginID() == plugin_id]

    def point_of(graph, name, side, port):
        item = pg.item_named(graph, side, name, port)
        require(item is not None, "%s draws its %s port %s" % (name, side, port))
        point = pg.view_point(graph, item)
        require(graph.viewport().rect().contains(point.toPoint()), "%s.%s is in view (at %r)" % (name, port, point))
        return point

    def take_python_errors():
        """What Python wrote to stderr since the last call, including exceptions raised in Qt slots
        such as the menu's choice."""
        catcher = getattr(sys.modules.get("__main__"), "catchErr", None)
        text = getattr(catcher, "value", "") if catcher is not None else ""
        if text:
            catcher.value = ""
        return text or ""

    def choose(popup, line_edit, list_view, text, plugin_id):
        """Filters the open menu by text and picks plugin_id's row with Enter; False when it is not
        listed."""
        line_edit.setText(text)
        QApplication.processEvents()
        model = list_view.model()
        items = getattr(model, "_items", [])
        row = next((r for r, item in enumerate(items) if item["menuobj"].property("natronPluginID") == plugin_id), -1)
        if not check(row >= 0, "the menu filtered by %r offers %s" % (text, plugin_id)):
            return False
        list_view.setCurrentIndex(model.index(row, 0))
        take_python_errors()
        sg.key_click(line_edit, Qt.Key_Return)
        QApplication.processEvents()
        # A shortcut may take the posted Return before the line edit, leaving the menu open.
        if popup.isVisible():
            report("NOTE Return left the menu open (Python errors: %r); choosing through returnPressed" % take_python_errors())
            line_edit.returnPressed.emit()
            QApplication.processEvents()
        errors = take_python_errors()
        check(not errors, "choosing %s raises no Python error (got %r)" % (plugin_id, errors))
        check(not popup.isVisible(), "choosing %s closes the menu" % plugin_id)
        return True

    def plain_drop(graph, builder, mix, label, diagnose):
        """Drags the closure1 input of mix to empty space and releases without a modifier. With
        diagnose, first logs what the press lands on, since the GUI edge is not readable from
        Python."""
        mix_full = pg.full_name(builder, mix)
        graph.centerOn(mix.getPosition()[0], mix.getPosition()[1])
        yield ("sleep", SETTLE_MS)
        start = point_of(graph, mix_full, "input", "closure1")
        end = start + QPointF(-160, 160)
        check(graph.viewport().rect().contains(end.toPoint()), "%s the drop point is in view (at %r)" % (label, end))
        ok = yield from sg.focus_graph(graph)
        require(ok, "the builder's graph has the focus")
        if diagnose:
            under = [(type(item).__name__, item.data(0), item.data(1)) for item in graph.items(start.toPoint())]
            report("NOTE %s model source of closure1 %r; items under the press point %r"
                   % (label, sg.input_source(mix, "closure1"), under))
        pg.press(graph, start)
        pg.move_to(graph, start, end)
        pg.release(graph, end)
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(mix, "closure1") is None, "%s a plain drop on empty space disconnects closure1" % label)
        check(sg.visible_popup() is None, "%s a plain drop opens no menu" % label)

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        shaders = sg.shader_targets()

        gt.section("build")
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        bsdf = sg.create(app, BSDF, 0, 0, builder)
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        bsdf_name = pg.full_name(builder, bsdf)
        graph.centerOn(260, 120)
        yield ("sleep", SETTLE_MS)
        start = point_of(graph, bsdf_name, "output", BSDF_OUTPUT)
        end = start + QPointF(300, 60)
        drop_scene = graph.mapToScene(end.toPoint())

        gt.section("shift-drop opens the filtered menu")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the builder's graph has the focus")
        shift_drag(graph, start, end)
        popup, line_edit, list_view = yield from sg.wait_for_popup()
        require(popup is not None, "a shift-drop on empty space opens the tab menu")
        ids = sg.listed_plugin_ids(tabtabtab_natron)
        report("NOTE the menu lists %d entries" % len(ids))
        check(MIX in ids and ADD in ids, "the menu offers %s and %s (got %r)" % (MIX, ADD, ids[:10]))
        check(MATH not in ids, "the menu leaves out %s, which takes no closure" % MATH)
        check(BACKDROP not in ids, "the menu leaves out Backdrop")
        others = sorted(pid for pid, targets in shaders.items() if "cycles" not in targets)
        check(bool(others), "the manifests list nodes of other renderers")
        listed_others = sorted(pid for pid in others if pid in ids)
        check(not listed_others, "the menu lists no node of another renderer (got %r)" % listed_others[:5])
        outside = sorted(pid for pid in ids if pid not in shaders or "cycles" not in shaders[pid])
        check(not outside, "the menu lists only Cycles nodes (also %r)" % outside[:5])
        gt.shot("port_graph_empty_drop_menu.png")

        gt.section("pick a node")
        before = len(children_of(builder, MIX))
        if not choose(popup, line_edit, list_view, "mix", MIX):
            sg.close_tab_menu(popup)
        ok = yield ("until", lambda: len(children_of(builder, MIX)) > before, sg.POLL_TIMEOUT_S)
        require(ok, "choosing %s creates it in the builder" % MIX)
        yield ("sleep", SETTLE_MS)
        mix = children_of(builder, MIX)[-1]
        x, y = mix.getPosition()[0:2]
        w, h = mix.getSize()[0:2]
        near = (x - DROP_REACH <= drop_scene.x() <= x + w + DROP_REACH
                and y - DROP_REACH <= drop_scene.y() <= y + h + DROP_REACH)
        check(near, "the node lands at the drop point %r (node at %r, size %r)" % ((drop_scene.x(), drop_scene.y()), (x, y), (w, h)))
        check(sg.input_source(mix, "closure1") == bsdf.getScriptName(),
              "the first closure input is connected to the BSDF (got %r)" % sg.input_source(mix, "closure1"))
        check(mix.getOutputForInput("closure1") == BSDF_OUTPUT, "closure1 reads the %s output" % BSDF_OUTPUT)
        mix_name = mix.getScriptName()
        mix = None

        gt.section("a plain drop disconnects, before undo")
        fresh = sg.create(app, MIX, 0, 300, builder)
        yield ("sleep", SETTLE_MS)
        sg.connect(bsdf, BSDF_OUTPUT, fresh, "closure1")
        yield ("sleep", SETTLE_MS)
        yield from plain_drop(graph, builder, fresh, "[plain drop before undo]", False)
        fresh.destroy()
        yield ("sleep", SETTLE_MS)
        fresh = None

        gt.section("one undo step")
        pg.trigger_edit("undo")
        ok = yield ("until", lambda: not children_of(builder, MIX), sg.POLL_TIMEOUT_S)
        check(ok, "one undo removes the node and its connection")
        pg.trigger_edit("redo")
        ok = yield ("until", lambda: len(children_of(builder, MIX)) == 1, sg.POLL_TIMEOUT_S)
        check(ok, "redo brings the node back")
        if ok:
            redone = children_of(builder, MIX)[0]
            check(redone.getScriptName() == mix_name, "redo brings back the same node (%r)" % redone.getScriptName())
            check(sg.input_source(redone, "closure1") == bsdf.getScriptName(), "redo restores the connection")
            redone = None

        gt.section("a plain drop disconnects, after redo")
        mix = children_of(builder, MIX)[0]
        yield from plain_drop(graph, builder, mix, "[plain drop after redo]", True)
        check(len(children_of(builder, MIX)) == 1, "a plain drop creates no node")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
