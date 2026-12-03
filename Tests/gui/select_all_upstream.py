"""E selects every node upstream of the selection through visible inputs, adding to the selection.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/select_all_upstream.py

Graph (input 0 listed first):
  r1 -> g1 -> merge(B=g1, A=r2) -> out
  r3 -> hider (Hide Inputs on) -> after
  loner (unconnected)
Asserts the exact selected set after E for:
  - out selected: out, merge, g1, r1, r2;
  - after selected: after, hider (r3 is behind Hide Inputs);
  - hider selected: hider alone;
  - loner then out selected with E: the union with the existing selection;
  - a second E leaves the set unchanged.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 300
WATCHDOG_S = 120

try:
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, require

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

    def make(plugin, name):
        node = app.createNode(plugin)
        node.setScriptName(name)
        return node

    def selected_names():
        return sorted(str(n.getScriptName()) for n in app.getSelectedNodes())

    def select(*nodes):
        app.clearSelection()
        for n in nodes:
            app.selectNode(n, False)
        QApplication.processEvents()

    def press_e(graph):
        graph.setFocus()
        QApplication.processEvents()
        QTest.keyClick(graph, Qt.Key_E)
        QApplication.processEvents()

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        graph = root_graph()

        r1 = make("Read", "r1")
        r2 = make("Read", "r2")
        r3 = make("Read", "r3")
        g1 = make("Grade", "g1")
        merge = make("Merge", "merge")
        out = make("Grade", "out")
        hider = make("Grade", "hider")
        after = make("Grade", "after")
        loner = make("Grade", "loner")
        require(g1.connectInput(0, r1), "connect g1 to r1")
        require(merge.connectInput(0, g1), "connect merge B to g1")
        require(merge.connectInput(1, r2), "connect merge A to r2")
        require(out.connectInput(0, merge), "connect out to merge")
        require(hider.connectInput(0, r3), "connect hider to r3")
        hider.getParam("hideInputs").setValue(True)
        require(after.connectInput(0, hider), "connect after to hider")
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        yield ("sleep", SETTLE_MS)

        gt.section("select upstream")
        select(out)
        press_e(graph)
        check(selected_names() == ["g1", "merge", "out", "r1", "r2"],
              "out: upstream through every connected input (%s)" % selected_names())
        press_e(graph)
        check(selected_names() == ["g1", "merge", "out", "r1", "r2"],
              "a second E leaves the selection unchanged (%s)" % selected_names())

        select(after)
        press_e(graph)
        check(selected_names() == ["after", "hider"],
              "after: stops at a node with Hide Inputs on (%s)" % selected_names())

        select(hider)
        press_e(graph)
        check(selected_names() == ["hider"], "hider: nothing upstream is added (%s)" % selected_names())

        select(loner, merge)
        press_e(graph)
        check(selected_names() == ["g1", "loner", "merge", "r1", "r2"],
              "loner and merge: adds to the existing selection (%s)" % selected_names())

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
