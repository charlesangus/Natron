"""Checks that keyboard focus stays in the node graph after a node is created from it.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/graph_focus_after_create.py

Asserts, for a node made from the Tab menu, one made from a toolbar menu and a Dot, which opens no
panel, made from the Tab menu:
  - the properties panel of the new node is open, except for the Dot;
  - QApplication.focusWidget() is the node graph or one of its children, once the event loop has
    settled;
  - a Tab key sent to the focused widget opens the Tab menu again.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 150

PROP_ID = "natronPluginID"

try:
    import NatronGui
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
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

    def focus_in_graph(graph):
        w = QApplication.focusWidget()
        return w is not None and (w is graph or graph.isAncestorOf(w))

    def describe_focus():
        w = QApplication.focusWidget()
        return "none" if w is None else gt.class_name(w)

    def nodes_menu_action(plugin_id):
        def walk(menu):
            for a in menu.actions():
                sub = gt.menu_of(a)
                if sub is not None:
                    found = walk(sub)
                    if found is not None:
                        return found
                elif a.property(PROP_ID) == plugin_id:
                    return a
            return None
        return walk(NatronGui.natron.nodesMenu())

    def put_focus_in(graph):
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        graph.setFocus()
        QApplication.processEvents()
        require(focus_in_graph(graph), "the graph holds focus before the creation")

    def check_after(label, graph, expect_panel=True):
        yield ("sleep", SETTLE_MS)
        if expect_panel:
            check(gt.any_panel_open(), "%s: the new node's panel is open" % label)
        check(focus_in_graph(graph), "%s: focus is in the node graph (it is in %s)" % (label, describe_focus()))
        target = QApplication.focusWidget() or graph
        QTest.keyClick(target, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        check(ok, "%s: Tab opens the Tab menu again" % label)
        menu = tab_menu()
        if menu is not None:
            QTest.keyClick(menu, Qt.Key_Escape)
            yield ("until", lambda: tab_menu() is None, 5.0)

    def create_from_tab_menu(graph, text):
        yield from put_focus_in(graph)
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens for %s" % text)
        menu = tab_menu()
        line_edit = menu.findChildren(QLineEdit)[0]
        line_edit.setText(text)
        yield ("sleep", SETTLE_MS)
        menu = tab_menu()
        line_edit = menu.findChildren(QLineEdit)[0]
        QTest.keyClick(line_edit, Qt.Key_Return)
        menu = None
        line_edit = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing %s" % text)

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        graph = root_graph()

        gt.section("create from the Tab menu")
        yield from create_from_tab_menu(graph, "Blur")
        yield from check_after("Tab menu", graph)

        gt.section("create from the toolbar menu")
        gt.close_all_panels()
        yield from put_focus_in(graph)
        action = nodes_menu_action("Grade")
        require(action is not None, "found Grade in the nodes menu")
        action.trigger()
        yield from check_after("toolbar menu", graph)

        gt.section("create a Dot from the Tab menu")
        gt.close_all_panels()
        yield from create_from_tab_menu(graph, "Dot")
        yield from check_after("Dot", graph, expect_panel=False)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
