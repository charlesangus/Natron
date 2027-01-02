"""Docs screenshot: a labelled Dot anchor and a Link to it across the Node Graph, the whole window.

A CheckerBoard into a Dot labelled "Plate" through Label Medium, which makes the Dot an anchor;
far below, a Link made from Link To Anchor's menu entry for "Plate" feeds a Grade that the Viewer
shows. The Link carries the anchor's name rather than a pipe across the graph.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

LABEL = "Plate"
LABEL_TITLE = "Label"
GROUP_PROPERTY = "natronAnchorGroup"
ANCHOR_GROUP = "Anchors"
HIDDEN_ANCHOR_MENU = "natronAnchorMenu"
ROW = 120
LINK_X = 700
GRAPH_SHARE = 0.65

try:
    from PySide6.QtCore import QEvent, QMetaObject, Qt
    from PySide6.QtGui import QKeyEvent
    from PySide6.QtWidgets import QApplication, QDialog, QDialogButtonBox, QLineEdit, QMenu

    import _docshot as ds
    import guitest as gt

    LINK_ID = "fr.inria.built-in.Link"
    ANCHOR_MENU = "anchorTabMenu"
    ANCHOR_MENU_FILTER = "anchorTabMenuFilter"

    _held = []

    def label_dialog():
        for w in QApplication.topLevelWidgets():
            try:
                if isinstance(w, QDialog) and w.isVisible() and w.windowTitle() == LABEL_TITLE:
                    _held.append(w)
                    return w
            except RuntimeError:
                continue
        return None

    def anchor_menu():
        for w in QApplication.topLevelWidgets():
            try:
                if w.objectName() == ANCHOR_MENU and w.isVisible():
                    _held.append(w)
                    return w
            except RuntimeError:
                continue
        return None

    def anchor_entries():
        menu = ds.main_window().findChild(QMenu, HIDDEN_ANCHOR_MENU)
        if menu is None:
            return []
        _held.append(menu)
        return [a for a in menu.actions() if a.text() == LABEL and a.property(GROUP_PROPERTY) == ANCHOR_GROUP]

    def links_of(app, name):
        out = []
        for n in app.getChildren():
            p = n.getParam("anchorName") if n.getPluginID() == LINK_ID else None
            if p is not None and p.getValue() == name:
                out.append(n)
        return out

    def focus_graph(app, graph, *nodes):
        app.clearSelection()
        if nodes:
            app.setSelection(list(nodes))
        yield from ds.activate()
        graph.setFocus()
        QApplication.processEvents()

    def build(app):
        checker = ds.create(app, "CheckerBoard", 0, 0)
        dot = ds.create(app, "Dot", 40, 2 * ROW)
        ds.connect(dot, 0, checker)
        graph = ds.root_graph()
        gt.require(ds.enlarge(graph, GRAPH_SHARE), "the Node Graph pane sits in a vertical splitter")

        yield from focus_graph(app, graph, dot)
        QMetaObject.invokeMethod(graph, "labelMedium")
        ok = yield ("until", lambda: label_dialog() is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "Label Medium opens the label prompt")
        dialog = label_dialog()
        fields = dialog.findChildren(QLineEdit)
        boxes = dialog.findChildren(QDialogButtonBox)
        gt.require(bool(fields) and bool(boxes), "the label prompt has a field and buttons")
        _held.extend(fields + boxes)
        fields[0].setText(LABEL)
        QApplication.processEvents()
        boxes[0].button(QDialogButtonBox.Ok).click()
        QApplication.processEvents()
        ok = yield ("until", lambda: label_dialog() is None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the label prompt closes")
        gt.require(bool(ds.param(dot, "dotAnchor").getValue()), "labelling the Dot makes it an anchor")

        yield from focus_graph(app, graph)
        QMetaObject.invokeMethod(graph, "linkToAnchor")
        ok = yield ("until", lambda: anchor_menu() is not None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "Link To Anchor opens the anchor menu")
        chosen = anchor_entries()
        gt.require(len(chosen) == 1, "the anchor menu lists %s among the anchors" % LABEL)
        menu_filter = anchor_menu().findChild(QLineEdit, ANCHOR_MENU_FILTER)
        gt.require(menu_filter is not None, "the anchor menu has a filter field")
        _held.append(menu_filter)
        QApplication.sendEvent(menu_filter, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
        QApplication.sendEvent(menu_filter, QKeyEvent(QEvent.KeyRelease, Qt.Key_Escape, Qt.NoModifier))
        QApplication.processEvents()
        ok = yield ("until", lambda: anchor_menu() is None, ds.POLL_TIMEOUT_S)
        gt.require(ok, "Escape closes the anchor menu")
        chosen[0].trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: len(links_of(app, LABEL)) == 1, ds.POLL_TIMEOUT_S)
        gt.require(ok, "choosing the entry creates a Link named after the label")
        link = links_of(app, LABEL)[0]
        link.setPosition(LINK_X, 4 * ROW)
        grade = ds.create(app, "Grade", LINK_X - 40, 5 * ROW)
        ds.connect(grade, 0, link)
        viewer = ds.viewer(app, grade)
        viewer.setPosition(LINK_X - 40, 6 * ROW)
        yield ("sleep", ds.SETTLE_MS)
        ds.fit_graph(app)
        yield from ds.wait_for_viewer()

    ds.run(app, build)
except Exception:
    import traceback
    try:
        trace = traceback.format_exc()
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL scene error: %s\n%s" % (trace.strip().splitlines()[-1], trace))
        os.write(2, trace.encode("utf-8", "replace"))
    finally:
        os._exit(1)
