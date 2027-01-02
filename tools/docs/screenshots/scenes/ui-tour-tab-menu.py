"""Docs screenshot: the Tab menu open over the Node Graph with "blur" typed, the whole window.

A CheckerBoard -> Grade chain with the Grade selected; Tab on the focused Node Graph opens the
menu at the pointer and the query is typed into its field, so it lists the nodes that match,
ranked, with their categories. The menu is a frameless top-level window that closes when the
main window takes the activation back, so the grab keeps the activation where Tab left it and
paints the menu over the screen grab.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

ROW = 120
QUERY = "blur"
GRAPH_SHARE = 0.65

try:
    from PySide6.QtCore import QEvent, Qt
    from PySide6.QtGui import QCursor, QKeyEvent
    from PySide6.QtWidgets import QApplication, QLineEdit

    import _docshot as ds
    import guitest as gt

    _held = []

    def tab_menus():
        found = [d for d in gt.widgets_of("TabTabTabWidget") if d.isVisible()]
        _held.extend(found)
        return found

    def build(app):
        checker = ds.create(app, "CheckerBoard", 0, 0)
        grade = ds.create(app, "Grade", 0, ROW)
        ds.connect(grade, 0, checker)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(0, 2 * ROW)
        graph = ds.root_graph()
        gt.require(ds.enlarge(graph, GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")
        yield ("sleep", ds.SETTLE_MS)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()

        app.clearSelection()
        app.selectNode(grade, True)
        yield from ds.activate()
        graph.setFocus()
        viewport = graph.viewport()
        _held.extend((graph, viewport))
        QCursor.setPos(viewport.mapToGlobal(viewport.rect().center()))
        QApplication.processEvents()
        QApplication.sendEvent(graph, QKeyEvent(QEvent.KeyPress, Qt.Key_Tab, Qt.NoModifier))
        QApplication.sendEvent(graph, QKeyEvent(QEvent.KeyRelease, Qt.Key_Tab, Qt.NoModifier))
        QApplication.processEvents()
        ok = yield ("until", lambda: bool(tab_menus()), ds.POLL_TIMEOUT_S)
        gt.require(ok, "Tab on the node graph opens the Tab menu")
        menu = tab_menus()[0]
        fields = menu.findChildren(QLineEdit)
        gt.require(bool(fields), "the Tab menu has a search field")
        _held.extend(fields)
        fields[0].setText(QUERY)
        QApplication.processEvents()
        yield ("sleep", ds.SETTLE_MS)
        gt.require(bool(tab_menus()), "the Tab menu stays open with the query typed")

    ds.run(app, build, overlays=tab_menus, reactivate=False)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
