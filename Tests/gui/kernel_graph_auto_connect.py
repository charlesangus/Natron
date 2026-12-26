"""Checks that every graph builder created from a node graph's Tab menu is placed and connected like
any other node.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/kernel_graph_auto_connect.py

For GeoKernelGraph, ParticleKernelGraph and USDMaterialBuilder on the root graph, and for a
KernelGroup inside a GeoKernelGraph's graph:
  - with one node selected, the builder is created below it with that node on its input 0 (the
    USDMaterialBuilder has no input when new, so nothing connects to it);
  - with nothing selected, the builder lands at the cursor where Tab was pressed, with input 0 free;
  - with two nodes selected, the builder's input 0 stays free.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 360
# Positions match to within a scene unit or two once the cursor's whole pixel is mapped back.
POSITION_TOLERANCE = 3.0

# Plug-in ID, Tab menu label, search text, whether a new one has an input to connect.
ROOT_BUILDERS = [
    ("GeoKernelGraph", "Geo Kernel Graph", "GeoKernelGraph", True),
    ("ParticleKernelGraph", "Particle Kernel Graph", "ParticleKernelGraph", True),
    ("USDMaterialBuilder", "USDMaterialBuilder", "USDMaterialBuilder", False),
]
KERNEL_HOST = "GeoKernelGraph"
KERNEL_GROUP = ("kernel_Group", "Group", "Group", True)
KERNEL_SOURCE = "kernel_Add"

try:
    import faulthandler
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sg
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def tab_menu():
        for d in gt.widgets_of("TabTabTabWidget"):
            if d.isVisible():
                return d
        return None

    def children(container):
        return container.getChildren()

    def script_names(container):
        return set(n.getScriptName() for n in children(container))

    def describe_input(node, index):
        src = node.getInput(index)
        return "none" if src is None else src.getScriptName()

    def row_name(entry):
        return entry.split("[")[0].strip()

    def show_root():
        # Creating a builder makes its inner graph the current tab of the pane, hiding the graph it
        # was created in, which then takes no Tab.
        yield ("sleep", 0)
        graph = sg.show_root_graph(app)
        require(graph is not None, "the root node graph is shown")
        return graph

    def show_inside(builder):
        def show():
            graph = yield from pg.show_builder(app, builder)
            return graph
        return show

    def create_from_tab(container, show_graph, plugin_id, label, query, selected):
        """Tab over the graph of container with exactly the nodes in selected selected, the cursor
        off the view's centre, searches for query and chooses plugin_id. Returns the created node and the scene point
        under the cursor."""
        names = script_names(container)
        # With no group, clearSelection() clears the last focused graph, which after a builder's
        # creation is its inner graph rather than the root graph it was created in.
        app.clearSelection(container)
        for node in selected:
            app.selectNode(node, False)
        QApplication.processEvents()
        graph = yield from show_graph()
        vp = graph.viewport()
        spot = QPoint(vp.width() * 3 // 10, vp.height() * 3 // 10)
        cursor = graph.mapToScene(spot)
        ok = yield from sg.focus_graph(graph, cursor)
        require(ok, "the main window is active")
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens")
        line_edit = tab_menu().findChildren(QLineEdit)[0]
        list_view = tab_menu().findChildren(QListView)[0]
        line_edit.setText(query)
        yield ("sleep", SETTLE_MS)
        model = list_view.model()
        entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
        row = next((r for r, e in enumerate(entries) if row_name(e) in (plugin_id, label)), -1)
        if not check(row >= 0, "the Tab menu offers %s (got %r)" % (plugin_id, entries)):
            QTest.keyClick(tab_menu(), Qt.Key_Escape)
            QApplication.processEvents()
            return None, cursor
        list_view.setCurrentIndex(model.index(row, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)
        line_edit = None
        list_view = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing %s" % plugin_id)
        ok = yield ("until", lambda: len(script_names(container) - names) > 0, POLL_TIMEOUT_S)
        if not check(ok, "choosing %s creates a node" % plugin_id):
            return None, cursor
        yield ("sleep", SETTLE_MS)
        created = [n for n in children(container) if n.getScriptName() not in names and n.getPluginID() == plugin_id]
        require(len(created) == 1, "one %s was created (%d new)" % (plugin_id, len(created)))
        return created[0], cursor

    def check_cases(container, show_graph, builder, make_source):
        plugin_id, label, query, connects = builder
        gt.section("%s with one node selected" % plugin_id)
        source = make_source(0)
        made, unused = yield from create_from_tab(container, show_graph, plugin_id, label, query, [source])
        if made is not None:
            if connects:
                check(made.getInput(0) is not None and made.getInput(0).getScriptName() == source.getScriptName(),
                      "%s is on the %s's input 0 (input 0 holds %s)"
                      % (source.getScriptName(), plugin_id, describe_input(made, 0)))
            else:
                check(made.getMaxInputCount() == 0 or made.getInput(0) is None,
                      "the new %s has no input connected (input 0 holds %s)" % (plugin_id, describe_input(made, 0)))
            check(made.getPosition()[1] > source.getPosition()[1],
                  "the %s is placed below %s (at %r, the source at %r)"
                  % (plugin_id, source.getScriptName(), made.getPosition(), source.getPosition()))
        gt.close_all_panels()

        gt.section("%s with nothing selected" % plugin_id)
        made, cursor = yield from create_from_tab(container, show_graph, plugin_id, label, query, [])
        if made is not None:
            check(made.getMaxInputCount() == 0 or made.getInput(0) is None,
                  "the %s's input 0 is free (it holds %s)" % (plugin_id, describe_input(made, 0)))
            pos = made.getPosition()
            check(abs(pos[0] - cursor.x()) <= POSITION_TOLERANCE and abs(pos[1] - cursor.y()) <= POSITION_TOLERANCE,
                  "the %s lands at the cursor (at %r, cursor %r)" % (plugin_id, pos, (cursor.x(), cursor.y())))
        gt.close_all_panels()

        gt.section("%s with two nodes selected" % plugin_id)
        first = make_source(1)
        second = make_source(2)
        made, unused = yield from create_from_tab(container, show_graph, plugin_id, label, query, [first, second])
        if made is not None:
            check(made.getMaxInputCount() == 0 or made.getInput(0) is None,
                  "the %s's input 0 is free with two nodes selected (it holds %s)" % (plugin_id, describe_input(made, 0)))
        gt.close_all_panels()

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()

        x = 3000.0
        for builder in ROOT_BUILDERS:
            def make_primitive(i, x=x):
                node = app.createNode("GeoPrimitive")
                require(node is not None, "create GeoPrimitive", gt.plugin_problem("GeoPrimitive"))
                node.setPosition(x + 300.0 * i, 0.0)
                return node
            yield from check_cases(app, show_root, builder, make_primitive)
            x += 1200.0

        host = sg.create(app, KERNEL_HOST, -3000.0, 0.0)
        yield ("sleep", SETTLE_MS)

        def make_kernel_source(i):
            return sg.create(app, KERNEL_SOURCE, -600.0 + 300.0 * i, 600.0, host)
        yield from check_cases(host, show_inside(host), KERNEL_GROUP, make_kernel_source)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
