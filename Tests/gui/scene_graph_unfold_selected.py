"""The Scene Graph panel's Unfold One Level: the toolbar button and the row menu entry open the
selected rows one level and nothing below them.

Opens a stage written at run time to $NATRON_GUI_TEST_OUT (/World holding A, B and C, each holding
a group that holds a cube) and checks:
  - the toolbar has an Unfold One Level button, disabled with no row selected;
  - with A and B selected, the button opens exactly A and B; their groups are listed, with their
    arrows, and stay closed; C stays closed; the status line says what it did;
  - the row menu has Unfold One Level above Unfold All Below, and it opens C alone;
  - the Shortcut Editor lists Scene Graph: Unfold One Level, unbound.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
WORLD = "/World"
TOPS = [WORLD + "/" + name for name in ("A", "B", "C")]
GROUPS = [top + "/Group" for top in TOPS]

try:
    import NatronEngine
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, Qt, QTimer
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QLabel, QMainWindow, QToolButton, QTreeView, QTreeWidget

    from guitest import OUT, check, finish, menu_of, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1

    def write_stage(path):
        lines = ["#usda 1.0", "(", '    defaultPrim = "World"', ")", "", 'def Xform "World"', "{"]
        for top in TOPS:
            lines += ['    def Xform "%s"' % top.split("/")[-1], "    {",
                      '        def Xform "Group"', "        {",
                      '            def Cube "Leaf"', "            {", "                double size = 0.1", "            }",
                      "        }", "    }"]
        lines.append("}")
        with open(path, "w") as f:
            f.write("\n".join(lines) + "\n")

    os.makedirs(OUT, exist_ok=True)
    stage_path = os.path.join(OUT, "scene-graph-unfold-selected.usda")
    write_stage(stage_path)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(stage_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def child(kind, name):
        p = panel()
        return hold(p.findChild(kind, name)) if p is not None else None

    def tree():
        return child(QTreeView, "sceneGraphTree")

    def model():
        t = tree()
        return hold(t.model()) if t is not None else None

    def button():
        return child(QToolButton, "sceneGraphUnfoldSelectedButton")

    def status():
        label = child(QLabel, "sceneGraphBulkStatus")
        return str(label.text()) if label is not None and label.isVisible() else ""

    def expanding():
        return bool(panel().property("natronSceneGraphUnfolding"))

    def rows(parent=QModelIndex(), fetch=True):
        """parent's rows; with fetch False only those read already."""
        m = model()
        if m is None:
            return []
        while fetch and m.canFetchMore(parent):
            m.fetchMore(parent)
        return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def find(path, fetch=True):
        parent = QModelIndex()
        found = QModelIndex()
        for depth in range(1, path.count("/") + 1):
            prefix = "/" + "/".join(path.strip("/").split("/")[:depth])
            found = QModelIndex()
            for index in rows(parent, fetch):
                if path_of(index) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def is_open(path):
        index = find(path, False)
        return index.isValid() and tree().isExpanded(index)

    def opened(paths):
        return [p for p in paths if is_open(p)]

    def listed(path):
        """Whether path's row was read, without reading it in."""
        return find(path, False).isValid()

    def select_rows(paths):
        t = tree()
        t.selectionModel().clearSelection()
        for path in paths:
            index = find(path)
            t.selectionModel().select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
            t.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def focus_tree():
        panel().activateWindow()
        QApplication.processEvents()
        tree().setFocus()
        QApplication.processEvents()

    def menu_entries(path):
        """The row menu on path's named actions, in order, as (objectName, text, enabled)."""
        entries = []

        def read():
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            for action in popup.actions():
                if action.objectName():
                    entries.append((str(action.objectName()), str(action.text()), action.isEnabled()))
            popup.close()

        select_rows([path])
        t = tree()
        QTimer.singleShot(300, read)
        t.customContextMenuRequested.emit(t.visualRect(find(path)).center())
        QApplication.processEvents()
        return entries

    def pick_in_menu(path, action_name):
        found = []

        def trigger():
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            for action in popup.findChildren(QAction):
                if action.objectName() == action_name:
                    found.append(action.isEnabled())
                    if action.isEnabled():
                        action.trigger()
                    break
            popup.close()

        select_rows([path])
        t = tree()
        t.scrollTo(find(path))
        QTimer.singleShot(300, trigger)
        t.customContextMenuRequested.emit(t.visualRect(find(path)).center())
        QApplication.processEvents()
        return found == [True]

    def finished():
        ok = yield ("until", lambda: not expanding(), POLL_TIMEOUT_S)
        check(ok, "the unfold finishes within %ds (status %r)" % (POLL_TIMEOUT_S, status()))
        return status()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def find_item(tree_widget, text, parent_text=None):
        m = tree_widget.model()
        for idx in m.match(m.index(0, 0), Qt.DisplayRole, text, -1, Qt.MatchExactly | Qt.MatchRecursive):
            parent = idx.parent()
            if parent_text is None or (parent.isValid() and parent.data() == parent_text):
                return idx
        return None

    def open_preferences():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is None or "edit" not in act.text().lower():
                    continue
                for a in menu.actions():
                    if "preferences" in a.text().lower():
                        a.trigger()
                        QApplication.processEvents()
                        panels = [w for w in widgets_of("PreferencesPanel") if w.isVisible()]
                        return panels[0] if len(panels) == 1 else None
        return None

    def check_shortcut_listed():
        prefs = open_preferences()
        require(prefs is not None, "the Preferences panel opens")
        page_trees = [w for w in prefs.findChildren(QTreeWidget) if w.columnCount() == 1]
        page = find_item(page_trees[0], "Shortcut Editor") if len(page_trees) == 1 else None
        require(page is not None, "found the Shortcut Editor page")
        page_trees[0].setCurrentIndex(page)
        QApplication.processEvents()
        shortcut_trees = [w for w in prefs.findChildren(QTreeWidget)
                          if w.columnCount() == 3 and w.headerItem() is not None and w.headerItem().text(0) == "Command"]
        require(len(shortcut_trees) == 1, "found the shortcuts tree")
        row = find_item(shortcut_trees[0], "Scene Graph: Unfold One Level", "3DViewer")
        check(row is not None, "the 3DViewer group lists Scene Graph: Unfold One Level")
        if row is not None:
            check(not str(row.siblingAtColumn(1).data() or ""),
                  "Scene Graph: Unfold One Level is unbound by default (got %r)" % (row.siblingAtColumn(1).data(),))
        prefs.close()
        QApplication.processEvents()

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        require(panel() is not None, "the Scene Graph panel exists")

        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and [path_of(i) for i in rows()] == [WORLD], POLL_TIMEOUT_S)
        require(ok, "the panel lists /World")
        ok = yield ("until", lambda: all(find(top).isValid() for top in TOPS), POLL_TIMEOUT_S)
        require(ok, "the panel lists A, B and C")
        tree().expand(find(WORLD))
        focus_tree()

        require(button() is not None, "the toolbar has an Unfold One Level button")
        check(str(button().text()) == "Unfold One Level", "the button reads Unfold One Level (got %r)" % button().text())
        check(str(button().toolTip()) == "Unfold One Level: opens the selected rows one level. Esc stops it.",
              "the button's tooltip says what it does (got %r)" % button().toolTip())
        tree().selectionModel().clearSelection()
        QApplication.processEvents()
        check(not button().isEnabled(), "Unfold One Level is disabled with no row selected")

        # The button on A and B.
        select_rows(TOPS[:2])
        ok = yield ("until", lambda: button().isEnabled(), POLL_TIMEOUT_S)
        require(ok, "Unfold One Level is enabled with A and B selected")
        button().click()
        summary = yield from finished()
        check(summary == "Unfolded 2 rows one level", "the status line says what it did (got %r)" % summary)
        check(opened(TOPS) == TOPS[:2], "exactly A and B are open (open %r)" % opened(TOPS))
        ok = yield ("until", lambda: listed(GROUPS[0]) and listed(GROUPS[1]), POLL_TIMEOUT_S)
        check(ok, "A's and B's groups are listed")
        check(not opened(GROUPS), "the groups below stay closed (open %r)" % opened(GROUPS))
        check(all(model().hasChildren(find(g, False)) for g in GROUPS[:2]), "A's and B's groups show their arrows")
        yield ("sleep", SETTLE_MS)
        shot("scene-graph-unfold-selected.png")

        # The row menu's entry, above Unfold All Below.
        entries = menu_entries(TOPS[2])
        names = [e[0] for e in entries]
        require("sceneGraphUnfoldSelected" in names, "the row menu has Unfold One Level (got %r)" % names)
        entry = entries[names.index("sceneGraphUnfoldSelected")]
        check(entry[1] == "Unfold One Level" and entry[2], "the entry reads Unfold One Level and is enabled (got %r)" % (entry,))
        check("sceneGraphUnfoldBelow" in names and names.index("sceneGraphUnfoldSelected") + 1 == names.index("sceneGraphUnfoldBelow"),
              "Unfold One Level sits just above Unfold All Below (got %r)" % names)
        yield ("sleep", SETTLE_MS)
        check(pick_in_menu(TOPS[2], "sceneGraphUnfoldSelected"), "the row menu's Unfold One Level triggers")
        summary = yield from finished()
        check(summary == "Unfolded 1 row one level", "the menu entry's status line says what it did (got %r)" % summary)
        check(opened(TOPS) == TOPS, "C opens too (open %r)" % opened(TOPS))
        check(not opened(GROUPS), "C's group stays closed (open %r)" % opened(GROUPS))

        check_shortcut_listed()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
