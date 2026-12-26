"""Checks that every kernel graph created from the node graph's Tab menu connects to the selected
node, like any other node, and stays unconnected when nothing is selected.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/kernel_graph_auto_connect.py

For GeoKernelGraph and ParticleKernelGraph:
  - with a GeoPrimitive selected, Tab on the node graph and the graph's entry create the graph
    with the GeoPrimitive on its first input;
  - with nothing selected, the graph created the same way has no input connected.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 200

GRAPHS = [
    ("GeoKernelGraph", "Geo Kernel Graph"),
    ("ParticleKernelGraph", "Particle Kernel Graph"),
]

try:
    import faulthandler
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

    import guitest as gt
    import shader_graph_util as sg
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def tab_menu():
        for d in gt.widgets_of("TabTabTabWidget"):
            if d.isVisible():
                return d
        return None

    def script_names():
        return set(n.getScriptName() for n in app.getChildren())

    def describe_input(node, index):
        src = node.getInput(index)
        return "none" if src is None else src.getScriptName()

    def row_name(entry):
        return entry.split("[")[0].strip()

    def create_from_tab(graph, plugin_id, label, selected):
        names = script_names()
        # With no group, clearSelection() clears the last focused graph, which after a kernel graph's
        # creation is its inner graph rather than the root graph it was created in.
        app.clearSelection(app)
        if selected is not None:
            app.selectNode(selected, False)
        QApplication.processEvents()
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        # Creating a kernel graph makes its inner graph the current tab of the pane, hiding the
        # root graph, which then takes no Tab.
        graph = sg.show_root_graph(app)
        require(graph is not None, "the root node graph is shown")
        graph.setFocus()
        QApplication.processEvents()
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens")
        line_edit = tab_menu().findChildren(QLineEdit)[0]
        list_view = tab_menu().findChildren(QListView)[0]
        line_edit.setText(plugin_id)
        yield ("sleep", SETTLE_MS)
        model = list_view.model()
        entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
        row = next((r for r, e in enumerate(entries) if row_name(e) in (plugin_id, label)), -1)
        if not check(row >= 0, "the Tab menu offers %s (got %r)" % (plugin_id, entries)):
            QTest.keyClick(tab_menu(), Qt.Key_Escape)
            QApplication.processEvents()
            return None
        list_view.setCurrentIndex(model.index(row, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)
        line_edit = None
        list_view = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing %s" % plugin_id)
        ok = yield ("until", lambda: len(script_names() - names) > 0, POLL_TIMEOUT_S)
        if not check(ok, "choosing %s creates a node" % plugin_id):
            return None
        yield ("sleep", SETTLE_MS)
        created = [n for n in app.getChildren() if n.getScriptName() not in names and n.getPluginID() == plugin_id]
        require(len(created) == 1, "one %s was created (%d new)" % (plugin_id, len(created)))
        return created[0]

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        graph = root_graph()

        x = 3000.0
        for plugin_id, label in GRAPHS:
            gt.section("%s connects to the selected node" % plugin_id)
            source = app.createNode("GeoPrimitive")
            require(source is not None, "create GeoPrimitive", gt.plugin_problem("GeoPrimitive"))
            source.setPosition(x, 0.0)
            made = yield from create_from_tab(graph, plugin_id, label, source)
            if made is not None:
                check(made.getInput(0) is not None and made.getInput(0).getScriptName() == source.getScriptName(),
                      "the GeoPrimitive is on the %s's input 0 (input 0 holds %s)" % (plugin_id, describe_input(made, 0)))
            gt.close_all_panels()

            gt.section("%s created with nothing selected" % plugin_id)
            made = yield from create_from_tab(graph, plugin_id, label, None)
            if made is not None:
                check(made.getInput(0) is None,
                      "the %s's input 0 is free (it holds %s)" % (plugin_id, describe_input(made, 0)))
            gt.close_all_panels()
            x += 800.0

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
