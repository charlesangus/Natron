"""The tab menu still lists generators (nodes with no input) while a node is selected.

Checks:
  - with a Blur selected, the tab menu lists Constant, and Blur's own kind filter still leaves out
    USDPrune, which takes no image;
  - with a USDRead (a scene) selected, the tab menu lists USDCube, a scene generator, and still
    leaves out Blur.

Screenshots: m732-<node>-<typed text>.png.
Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/m732-gui/out Tests/gui/run-gui-test.sh Tests/gui/m732_tab_generators.py build/release/App/Natron
Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0

try:
    import NatronEngine
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QCursor
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def select_only(node):
        app.clearSelection()
        app.selectNode(node, False)
        QApplication.processEvents()

    def row_name(entry):
        return entry.split("[")[0].strip()

    def menu_lists(selected, texts):
        """Opens the tab menu with `selected` selected and returns {text: names listed for it}."""
        select_only(selected)
        graph = root_graph()
        win = main_window()
        if not check(win is not None, "the main window exists before Tab is sent for %s" % selected.getScriptName()):
            return None
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        if not check(ok, "the main window is active"):
            return None
        graph.setFocus()
        viewport = graph.viewport()
        if not viewport.rect().contains(viewport.mapFromGlobal(QCursor.pos())):
            QCursor.setPos(viewport.mapToGlobal(viewport.rect().center()))
        QApplication.processEvents()
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: any(d.isVisible() for d in gt.widgets_of("TabTabTabWidget")), POLL_TIMEOUT_S)
        if not check(ok, "Tab on the graph with %s selected opens the tab menu" % selected.getScriptName()):
            return None
        popup = next(d for d in gt.widgets_of("TabTabTabWidget") if d.isVisible())
        line_edit = popup.findChildren(QLineEdit)[0]
        view = popup.findChildren(QListView)[0]
        found = {}
        for text in texts:
            line_edit.setText(text)
            QApplication.processEvents()
            model = view.model()
            found[text] = [row_name(str(model.index(r, 0).data())) for r in range(model.rowCount())]
            gt.shot("m732-%s-%s.png" % (selected.getScriptName(), text))
        QTest.keyClick(popup, Qt.Key_Escape)
        QApplication.processEvents()
        ok = yield ("until", lambda: not any(d.isVisible() for d in gt.widgets_of("TabTabTabWidget")), POLL_TIMEOUT_S)
        if not check(ok, "Escape closes the tab menu for %s" % selected.getScriptName()):
            return None
        return found

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        blur = create("Blur", 0, 0)
        usd = create("USDRead", 300, 0)
        gt.close_all_panels()

        found = yield from menu_lists(blur, ("Constant", "USDPrune"))
        require(found is not None, "the tab menu opened for the Blur")
        report("NOTE with Blur selected: %r" % (found,))
        check("Constant" in found["Constant"], "an image selection lists Constant, a generator (got %r)" % (found["Constant"],))
        check("USDPrune" not in found["USDPrune"], "an image selection leaves out USDPrune (got %r)" % (found["USDPrune"],))

        found = yield from menu_lists(usd, ("USDCube", "Blur"))
        require(found is not None, "the tab menu opened for the USDRead")
        report("NOTE with USDRead selected: %r" % (found,))
        check("USDCube" in found["USDCube"], "a scene selection lists USDCube, a scene generator (got %r)" % (found["USDCube"],))
        check("Blur" not in found["Blur"], "a scene selection leaves out Blur (got %r)" % (found["Blur"],))

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
