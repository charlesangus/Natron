"""Docs screenshot: the Scene Graph panel beside the 3D view with a prim selected, the whole window.

The ui-tour-scene-hierarchy graph (see _uitour.transformed_pair). The Scene Graph panel is moved
into a split of the Viewer's pane, its tree expanded to /Left/Box and /Right/Ball, and the Ball's
row selected, which selects the prim in the 3D view and fills the breadcrumb bar above it.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "tools", "docs", "screenshots", "scenes"))

PANEL_TAB = "sceneGraph"
SELECTED = "/Right/Ball"
PARENT = "/Right"

try:
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, Qt
    from PySide6.QtWidgets import QApplication, QTreeView

    import _docshot as ds
    import _uitour as ut
    import guitest as gt

    PATH_ROLE = Qt.UserRole + 1
    _held = []

    def panel():
        panels = [p for p in gt.widgets_of("SceneGraphPanel")]
        if panels:
            _held.append(panels[0])
            return panels[0]
        return None

    def tree():
        p = panel()
        t = p.findChild(QTreeView, "sceneGraphTree") if p is not None else None
        if t is not None:
            _held.append(t)
        return t

    def rows(parent=QModelIndex()):
        t = tree()
        m = t.model() if t is not None else None
        if m is None:
            return []
        _held.append(m)
        while m.canFetchMore(parent):
            m.fetchMore(parent)
        return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]

    def row_of(path, parent=QModelIndex()):
        for index in rows(parent):
            if str(index.data(PATH_ROLE)) == path:
                return index
        return QModelIndex()

    def build(app):
        ut.transformed_pair(app)
        ds.fit_graph(app)
        yield from ut.show_scene()
        yield from ut.dock_beside_viewer(app, PANEL_TAB, lambda: panel() is not None and panel().isVisible())

        ok = yield ("until", lambda: row_of(SELECTED, row_of(PARENT)).isValid(), ds.POLL_TIMEOUT_S)
        gt.require(ok, "the tree lists %s" % SELECTED)
        tree().expandAll()
        index = row_of(SELECTED, row_of(PARENT))
        selection = tree().selectionModel()
        selection.clearSelection()
        selection.select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
        selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        QApplication.processEvents()
        yield ("sleep", ds.SETTLE_MS)
        yield from ut.show_scene()
        ds.fit_graph(app)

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
