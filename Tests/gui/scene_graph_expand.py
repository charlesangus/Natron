"""The Scene Graph panel's fold commands: Unfold All Below, Unfold To <kind> and Fold All Below,
from the row menu, Shift-click on a branch arrow, *, the toolbar's Unfold and Fold buttons and a
key bound in the Shortcut Editor.

Opens Tests/fixtures/sceneKindPayloads/world.usda (its island assembly holds payloads of components,
the bush of the custom kind natronTestTree that scene_graph_expand.pxrplugins registers, each holding
a subcomponent payload) and a wide stage written at run time to $NATRON_GUI_TEST_OUT (100 groups of
50 rows, each row holding a cube, and 5 unloaded payloads), and checks:
  - the toolbar, one row, holds the docked panel to at most TOOLBAR_BUDGET px and holds Unfold and
    Fold after Reset to Graph in order, showing the leading ones whole and folding the rest into »;
    both are disabled with no row selected;
  - Unfold To Component on the island, its components loaded, opens the island and the grove and
    leaves every component row shown and closed;
  - Unfold To natronTestTree shows the bush closed and leaves the grove, where nothing matches, as it
    was: closed, or open when it was open;
  - Unfold To Assembly on the island, itself an assembly, finds none below it and leaves it closed;
  - Unfold All Below opens every row under the island and leaves the unloaded subcomponent payloads
    closed and unloaded, and says so;
  - Fold All Below closes every row under the island;
  - * on the current row, Shift-click on its arrow, the toolbar buttons in Below and To Component
    scope, and Scene Graph: Unfold All Below, Fold All Below and Unfold To Component bound to H,
    J and L do the same and load nothing; Shift-click on an open row's arrow collapses all below it;
  - on the wide stage Unfold All Below opens all 5,101 rows with children and no payload, and a timer
    posted as it starts fires while it is still running;
  - Esc stops a long expansion, leaving the rows it opened open, and the status line says Stopped;
  - switching the viewer to another node stops an expansion under way before the panel's model
    resets, and clears its status line;
  - a plain click on an unloaded row's arrow still opens and loads it.

Screenshots go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

# The most width the Scene Graph panel's toolbar may hold the panel to: its widest group, the Display
# section, with room for font differences.
TOOLBAR_BUDGET = 480
POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
WIDE_TIMEOUT_S = 240.0
SETTLE_MS = 400
WORLD = "/World"
ISLAND = "/World/Island"
GROVE = ISLAND + "/Grove"
TREE_A = GROVE + "/TreeA"
TREE_B = GROVE + "/TreeB"
ROCK = ISLAND + "/Rock"
BUSH = ISLAND + "/Bush"
LEAVES_A = TREE_A + "/Leaves"
LEAVES_B = TREE_B + "/Leaves"
MOSS = ROCK + "/Moss"
BERRIES = BUSH + "/Berries"
COMPONENTS = [TREE_A, TREE_B, ROCK, BUSH]
SUBCOMPONENTS = [LEAVES_A, LEAVES_B, MOSS, BERRIES]
WIDE = "/Wide"
WIDE_GROUPS = 100
WIDE_ROWS = 50
WIDE_PAYLOADS = 5
WIDE_OPENED = 1 + WIDE_GROUPS + WIDE_GROUPS * WIDE_ROWS

STATE_NONE, STATE_UNLOADED, STATE_LOADING, STATE_LOADED, STATE_FAILED = range(5)

try:
    import NatronEngine
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, QPoint, QRect, Qt, QTimer
    from PySide6.QtGui import QAction
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QApplication, QComboBox, QLabel, QLineEdit, QMainWindow, QMenu, QPushButton, QToolButton, QTreeView,
                                   QTreeWidget, QWidget)

    from guitest import FIXTURES, OUT, check, finish, menu_of, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1
    STATE_ROLE = Qt.UserRole + 3

    scene_path = os.path.join(FIXTURES, "sceneKindPayloads", "world.usda")
    require(os.path.isfile(scene_path), "the fixture %s exists" % scene_path)
    bush_path = os.path.join(FIXTURES, "sceneKindPayloads", "bush.usda")

    def write_wide(path):
        """A stage of WIDE_GROUPS groups of WIDE_ROWS rows, each row holding a cube, and WIDE_PAYLOADS
        unloaded payloads; written at run time so that no large fixture is committed."""
        lines = ["#usda 1.0", "(", '    defaultPrim = "Wide"', ")", "", 'def Xform "Wide"', "{"]
        for g in range(WIDE_GROUPS):
            lines.append('    def Xform "G%03d"' % g)
            lines.append("    {")
            if g < WIDE_PAYLOADS:
                lines.append('        def Xform "P" (')
                lines.append("            prepend payload = @%s@" % bush_path)
                lines.append("        )")
                lines.append("        {")
                lines.append("        }")
            for r in range(WIDE_ROWS):
                lines.append('        def Xform "I%02d"' % r)
                lines.append("        {")
                lines.append('            def Cube "Leaf"')
                lines.append("            {")
                lines.append("                double size = 0.01")
                lines.append("            }")
                lines.append("        }")
            lines.append("    }")
        lines.append("}")
        with open(path, "w") as f:
            f.write("\n".join(lines) + "\n")

    os.makedirs(OUT, exist_ok=True)
    wide_path = os.path.join(OUT, "scene-graph-expand-wide.usda")
    write_wide(wide_path)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    wide = app.createNode("USDRead")
    require(wide is not None, "create a second USDRead")
    wide.getParam("initialDraw").setValue(0)
    wide.getParam("filename").setValue(wide_path)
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

    def scope_combo():
        return child(QComboBox, "sceneGraphBulkScope")

    def expand_button():
        return child(QToolButton, "sceneGraphUnfold")

    def collapse_button():
        return child(QToolButton, "sceneGraphFold")

    def status():
        label = child(QLabel, "sceneGraphBulkStatus")
        return str(label.text()) if label is not None and label.isVisible() else ""

    def expanding():
        return bool(panel().property("natronSceneGraphUnfolding"))

    def slices():
        return int(panel().property("natronSceneGraphUnfoldSlices") or 0)

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def rows(parent=QModelIndex(), fetch=True):
        """parent's rows; with fetch False only those read already, so that a check sees the rows
        the panel read rather than reading more in."""
        m = model()
        if m is None:
            return []
        while fetch and m.canFetchMore(parent):
            m.fetchMore(parent)
        return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def find(path, fetch=True):
        """The index of path's row, reading the tree down to it unless fetch is False; an invalid
        index when absent."""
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

    def state(path, fetch=True):
        index = find(path, fetch)
        return index.data(STATE_ROLE) if index.isValid() else None

    def states(paths, fetch=False):
        return [state(p, fetch) for p in paths]

    def is_open(path):
        """Whether path's row is read and open; reads nothing in."""
        index = find(path, False)
        return index.isValid() and tree().isExpanded(index)

    def opened(paths):
        return [p for p in paths if is_open(p)]

    def shown(path):
        """Whether path's row is in the tree's laid-out rows: every ancestor is open."""
        parts = path.strip("/").split("/")
        return all(is_open("/" + "/".join(parts[:d])) for d in range(1, len(parts)))

    def all_loaded(paths):
        return lambda: all(state(p) == STATE_LOADED for p in paths)

    def select_rows(paths):
        t = tree()
        t.selectionModel().clearSelection()
        for path in paths:
            index = find(path)
            t.selectionModel().select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
            t.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def set_scope(scope):
        combo = scope_combo()
        index = combo.findData(scope)
        check(index >= 0, "the scope combo offers %s" % scope)
        combo.setCurrentIndex(index)

    def focus_tree():
        panel().activateWindow()
        QApplication.processEvents()
        tree().setFocus()
        QApplication.processEvents()

    def pick_in_menu(path, action_name):
        """Opens the row menu on path and triggers the action named action_name, wherever it is in it."""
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

    def menu_texts(path):
        """{objectName: text} of the row menu on path's actions."""
        texts = {}

        def read():
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            for action in popup.findChildren(QAction):
                if action.objectName():
                    texts[str(action.objectName())] = str(action.text())
            popup.close()

        select_rows([path])
        t = tree()
        QTimer.singleShot(300, read)
        t.customContextMenuRequested.emit(t.visualRect(find(path)).center())
        QApplication.processEvents()
        return texts

    def shoot_menu(path, action_name, name):
        """Opens the row menu on path down to the action named action_name and shoots it, triggering nothing."""
        found = []

        def close_popups():
            for _ in range(8):
                popup = QApplication.activePopupWidget()
                if popup is None:
                    return
                popup.close()

        def take():
            shot(name)
            close_popups()

        def expand():
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            target = None
            for action in popup.findChildren(QAction):
                if action.objectName() == action_name:
                    target = action
                    break
            if target is None:
                close_popups()
                return
            menus = []
            holder = target.parent()
            while isinstance(holder, QMenu) and holder is not popup:
                menus.append(holder)
                holder = holder.parent()
            above = popup
            for menu in reversed(menus):
                above.setActiveAction(menu.menuAction())
                above = menu
            above.setActiveAction(target)
            found.append(True)
            QTimer.singleShot(SETTLE_MS, take)

        select_rows([path])
        t = tree()
        QTimer.singleShot(300, expand)
        t.customContextMenuRequested.emit(t.visualRect(find(path)).center())
        QApplication.processEvents()
        return found == [True]

    def arrow_point(path):
        """The centre of path's branch arrow in the tree's viewport."""
        t = tree()
        index = find(path)
        t.scrollTo(index)
        QApplication.processEvents()
        r = t.visualRect(index)
        return QPoint(r.left() - t.indentation() // 2, r.center().y())

    def shift_click_arrow(path):
        focus_tree()
        QTest.mouseClick(tree().viewport(), Qt.LeftButton, Qt.ShiftModifier, arrow_point(path))

    def finished(timeout=POLL_TIMEOUT_S):
        """Waits for the unfolder to finish; returns the status line it leaves."""
        ok = yield ("until", lambda: not expanding(), timeout)
        check(ok, "the expand command finishes within %ds (status %r)" % (timeout, status()))
        return status()

    def panel_rect(widget):
        return QRect(widget.mapTo(panel(), QPoint(0, 0)), widget.size())

    def check_toolbar(names):
        """Checks that the toolbar, one row folding its trailing entries into a "»" menu, holds the
        panel to at most TOOLBAR_BUDGET px; that of its widgets named names, in that order, those it
        shows come first and show whole inside the panel on one line in order; and that the rest are
        folded, the » button showing and its menu listing each folded button by its text. Reports its
        extent and shoots it. Returns its rectangle."""
        bar = child(QWidget, "sceneGraphToolbar")
        require(bar is not None, "the panel has the toolbar")
        widgets = [child(QWidget, n) for n in names]
        missing = [n for n, w in zip(names, widgets) if w is None]
        require(not missing, "the toolbar has %r (missing %r)" % (names, missing))
        width = panel().width()
        need = bar.minimumSizeHint().width()
        shown = [w.isVisible() for w in widgets]
        count = shown.index(False) if False in shown else len(shown)
        prefix = count > 0 and not any(shown[count:])
        on_bar = [(n, w) for n, w in zip(names, widgets) if w.isVisible()]
        rects = [panel_rect(w) for _, w in on_bar]
        out = [n for (n, _), r in zip(on_bar, rects) if r.left() < 0 or r.right() >= width]
        squeezed = [n for n, w in on_bar if w.width() < w.minimumSizeHint().width()]
        ordered = all(rects[i].right() < rects[i + 1].left() for i in range(len(rects) - 1))
        one_line = all(r.top() < rects[0].bottom() and r.bottom() > rects[0].top() for r in rects)
        area = panel_rect(bar)
        report("NOTE toolbar: panel %d px wide, toolbar %dx%d, its minimumSizeHint %d px wide, %d of %d named widgets shown"
               % (width, area.width(), area.height(), need, count, len(names)))
        check(need <= TOOLBAR_BUDGET,
              "the toolbar holds the panel to at most %d px (its minimumSizeHint is %d px wide)" % (TOOLBAR_BUDGET, need))
        check(prefix and not out and not squeezed and ordered and one_line,
              "the toolbar shows its leading widgets whole in the panel on one line in order (shown %r, past the edge %r, squeezed %r, ordered %r, one line %r)"
              % ([n for n, _ in on_bar], out, squeezed, ordered, one_line))
        if count < len(names):
            more = bar.findChild(QToolButton, "overflowButton")
            check(more is not None and more.isVisible(), "the toolbar shows its » button while it folds %r" % (names[count:],))
            menu = bar.findChild(QMenu, "overflowMenu")
            listed = []
            if menu is not None:
                menu.aboutToShow.emit()
                listed = [str(a.text()) for a in menu.actions() if not a.isSeparator()]
            folded = [str(w.text()) for w in widgets[count:] if isinstance(w, QToolButton) and str(w.text())]
            lost = [t for t in folded if t not in listed]
            check(not lost, "the toolbar's » menu lists every folded button (missing %r; listed %r)" % (lost, listed))
        path = os.path.join(OUT, "scene-graph-expand-row-toolbar.png")
        if panel().grab(area).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)
        return area

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def view_input(node):
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def find_item(tree_widget, text, parent_text=None):
        # Model indexes, not QTreeWidgetItem wrappers: the Preferences trees' item wrappers
        # report their C++ object deleted by the time they are used (see m45_tab_menu.py).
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

    def rebind(bindings):
        """Binds each (label, key, key_name) of bindings, a command of the 3DViewer group, to key in
        the Shortcut Editor, after checking that every expand command is unbound by default."""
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
        keys = shortcut_trees[0]
        group = find_item(keys, "3DViewer")
        require(group is not None, "the shortcuts tree has a 3DViewer group")
        keys.expand(group)
        for listed in ("Scene Graph: Unfold All Below", "Scene Graph: Unfold To Assembly", "Scene Graph: Unfold To Component",
                       "Scene Graph: Unfold To Subcomponent", "Scene Graph: Fold All Below"):
            row = find_item(keys, listed, "3DViewer")
            check(row is not None, "the 3DViewer group lists %s" % listed)
            if row is not None:
                check(not str(row.siblingAtColumn(1).data() or ""), "%s is unbound by default (got %r)" % (listed, row.siblingAtColumn(1).data()))
        for label, key, key_name in bindings:
            row = find_item(keys, label, "3DViewer")
            require(row is not None, "the 3DViewer group has a %s row" % label)
            keys.setCurrentIndex(row)
            keys.scrollTo(row)
            QApplication.processEvents()
            editors = [w for w in prefs.findChildren(QLineEdit) if w.placeholderText() == "Type to set shortcut" and w.isVisible()]
            validate = [w for w in prefs.findChildren(QPushButton) if w.text() == "Validate" and w.isVisible()]
            require(len(editors) == 1 and len(validate) == 1, "found the %s field and its Validate button" % label)
            editors[0].clear()
            QTest.keyClick(editors[0], key)
            QApplication.processEvents()
            check(key_name in editors[0].text(), "the field records %s (%r)" % (key_name, editors[0].text()))
            validate[0].click()
            QApplication.processEvents()
            row = find_item(keys, label, "3DViewer")
            check(row is not None and key_name in str(row.siblingAtColumn(1).data()), "the %s row shows %s (%r)"
                  % (label, key_name, row.siblingAtColumn(1).data() if row is not None else None))
        prefs.close()
        QApplication.processEvents()

    BELOW_ISLAND = [ISLAND, GROVE] + COMPONENTS

    def check_all_below(how, summary):
        check(summary == "Unfolded 6 rows; 4 unloaded payloads not unfolded",
              "%s says what it did (got %r)" % (how, summary))
        check(opened(BELOW_ISLAND) == BELOW_ISLAND, "%s opens the island, the grove and every component (open %r)" % (how, opened(BELOW_ISLAND)))
        check(not opened(SUBCOMPONENTS), "%s leaves the unloaded subcomponents closed (open %r)" % (how, opened(SUBCOMPONENTS)))

    def check_nothing_loaded(how):
        yield ("sleep", SETTLE_MS * 2)
        check(states(SUBCOMPONENTS) == [STATE_UNLOADED] * len(SUBCOMPONENTS),
              "%s loads no subcomponent (states %r)" % (how, states(SUBCOMPONENTS)))

    def collapse_island(how):
        ok = pick_in_menu(ISLAND, "sceneGraphFoldBelow")
        check(ok, "%s: the row menu has an enabled Fold All Below" % how)
        summary = yield from finished()
        check(summary.startswith("Folded "), "%s: Fold All Below says what it did (got %r)" % (how, summary))
        check(not opened(BELOW_ISLAND + SUBCOMPONENTS), "%s: Fold All Below closes every row under the island (open %r)"
              % (how, opened(BELOW_ISLAND + SUBCOMPONENTS)))
        check(is_open(WORLD), "%s: Fold All Below leaves the row above the island open" % how)

    def check_to_component(how, summary):
        check(summary.startswith("Unfolded to ") and "Stopped" not in summary,
              "%s says what it did (got %r)" % (how, summary))
        check(is_open(ISLAND) and is_open(GROVE), "%s opens the island and the grove (open %r)" % (how, opened([ISLAND, GROVE])))
        check(all(shown(c) for c in COMPONENTS), "%s shows every component row (shown %r)" % (how, [shown(c) for c in COMPONENTS]))
        check(not opened(COMPONENTS), "%s opens no component (open %r)" % (how, opened(COMPONENTS)))

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        require(panel() is not None, "the Scene Graph panel exists")

        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and [path_of(i) for i in rows()] == [WORLD], POLL_TIMEOUT_S)
        require(ok, "the panel lists /World")
        ok = yield ("until", lambda: find(ISLAND).isValid(), POLL_TIMEOUT_S)
        require(ok, "the panel lists the island")
        tree().expand(find(WORLD))

        # The toolbar row and its buttons.
        require(expand_button() is not None and collapse_button() is not None, "the toolbar has Unfold and Fold buttons")
        check(str(expand_button().text()) == "Unfold" and str(collapse_button().text()) == "Fold",
              "the buttons read Unfold and Fold (got %r, %r)" % (expand_button().text(), collapse_button().text()))
        check_toolbar(["sceneGraphBulkScope", "sceneGraphBulk_load", "sceneGraphBulk_clearBelow", "sceneGraphResetDrawStates",
                       "sceneGraphUnfoldSelectedButton", "sceneGraphUnfold", "sceneGraphFold"])
        tree().selectionModel().clearSelection()
        QApplication.processEvents()
        check(not expand_button().isEnabled() and not collapse_button().isEnabled(), "Unfold and Fold are disabled with no row selected")

        # The row menu's entries.
        texts = menu_texts(ISLAND)
        for name, text in (("sceneGraphUnfoldBelow", "Unfold All Below"), ("sceneGraphFoldBelow", "Fold All Below"),
                           ("sceneGraphUnfoldTo_assembly", "Assembly"), ("sceneGraphUnfoldTo_component", "Component"),
                           ("sceneGraphUnfoldTo_subcomponent", "Subcomponent")):
            check(texts.get(name) == text, "the row menu has %s reading %r (got %r)" % (name, text, texts.get(name)))
        check("sceneGraphUnfoldTo_natronTestTree" in texts, "the row menu's Unfold To lists the custom kind natronTestTree (got %r)" % sorted(texts))
        check(shoot_menu(ISLAND, "sceneGraphUnfoldTo_component", "scene-graph-expand-menu.png"), "shot the row menu's Unfold To")
        yield ("sleep", SETTLE_MS)

        # Components loaded, subcomponents not.
        select_rows([ISLAND])
        set_scope("component")
        ok = yield ("until", lambda: child(QToolButton, "sceneGraphBulk_load").isEnabled(), POLL_TIMEOUT_S)
        require(ok, "Load is enabled in To Component scope")
        child(QToolButton, "sceneGraphBulk_load").click()
        ok = yield ("until", all_loaded([ISLAND] + COMPONENTS), POLL_TIMEOUT_S)
        require(ok, "Load To Component loads the island and its components (states %r)" % (states([ISLAND] + COMPONENTS, True),))
        ok = yield ("until", lambda: all(state(p) is not None for p in SUBCOMPONENTS), POLL_TIMEOUT_S)
        require(ok, "the subcomponent rows are listed")
        tree().collapse(find(ISLAND))
        tree().collapse(find(GROVE))
        yield ("sleep", SETTLE_MS)

        # Unfold To Component from the row menu.
        check(pick_in_menu(ISLAND, "sceneGraphUnfoldTo_component"), "the row menu has an enabled Unfold To Component")
        summary = yield from finished()
        check_to_component("Unfold To Component", summary)
        yield from check_nothing_loaded("Unfold To Component")
        shot("scene-graph-expand-to-component.png")
        yield from collapse_island("after Unfold To Component")

        # Unfold To a custom kind: the grove holds none, so stays closed.
        check(pick_in_menu(ISLAND, "sceneGraphUnfoldTo_natronTestTree"), "the row menu has an enabled Unfold To natronTestTree")
        summary = yield from finished()
        check(is_open(ISLAND) and shown(BUSH) and not is_open(BUSH), "Unfold To natronTestTree shows the bush closed (open %r)" % opened([ISLAND, BUSH]))
        check(not is_open(GROVE), "Unfold To natronTestTree leaves the grove, which holds none, closed")
        # A branch open already stays open where nothing matches below it.
        tree().expand(find(GROVE))
        check(pick_in_menu(ISLAND, "sceneGraphUnfoldTo_natronTestTree"), "the row menu has an enabled Unfold To natronTestTree again")
        summary = yield from finished()
        check(summary.startswith("Unfolded to ") and "Stopped" not in summary,
              "Unfold To natronTestTree over the open grove says what it did (got %r)" % summary)
        check(is_open(GROVE), "Unfold To natronTestTree leaves the open grove, which holds none, open")
        check(shown(BUSH) and not is_open(BUSH), "Unfold To natronTestTree over the open grove shows the bush closed")
        yield from collapse_island("after Unfold To natronTestTree over the open grove")

        # Unfold To Assembly on the island, an assembly, looks below it, where none is.
        check(pick_in_menu(ISLAND, "sceneGraphUnfoldTo_assembly"), "the row menu has an enabled Unfold To Assembly")
        summary = yield from finished()
        check(summary == "Unfolded to 0 assemblies under 1 row",
              "Unfold To Assembly on the island finds no assembly below it, not the island (got %r)" % summary)
        check(not is_open(ISLAND), "Unfold To Assembly leaves the island, which holds none, closed")

        # Unfold All Below from the row menu.
        check(pick_in_menu(ISLAND, "sceneGraphUnfoldBelow"), "the row menu has an enabled Unfold All Below")
        summary = yield from finished()
        check_all_below("Unfold All Below", summary)
        yield from check_nothing_loaded("Unfold All Below")
        shot("scene-graph-expand-all-below.png")
        yield from collapse_island("after Unfold All Below")

        # * on the current row.
        select_rows([ISLAND])
        focus_tree()
        QTest.keyClick(tree(), Qt.Key_Asterisk)
        summary = yield from finished()
        check_all_below("*", summary)
        yield from check_nothing_loaded("*")

        # Shift-click on an open row's arrow collapses all below; on a closed one it expands all below.
        shift_click_arrow(ISLAND)
        summary = yield from finished()
        check(summary.startswith("Folded "), "Shift-click on the open island's arrow collapses all below (got %r)" % summary)
        check(not opened(BELOW_ISLAND), "Shift-click on the open island's arrow closes every row under it (open %r)" % opened(BELOW_ISLAND))
        shift_click_arrow(ISLAND)
        summary = yield from finished()
        check_all_below("Shift-click on the island's arrow", summary)
        yield from check_nothing_loaded("Shift-click")

        # The toolbar buttons, driven by the scope combo.
        select_rows([ISLAND])
        set_scope("component")
        check(collapse_button().isEnabled(), "Fold is enabled with a row selected")
        collapse_button().click()
        summary = yield from finished()
        check(not opened(BELOW_ISLAND), "Fold in To Component scope collapses all below (open %r)" % opened(BELOW_ISLAND))
        select_rows([ISLAND])
        expand_button().click()
        summary = yield from finished()
        check_to_component("Unfold in To Component scope", summary)
        collapse_button().click()
        yield from finished()
        select_rows([ISLAND])
        set_scope("below")
        expand_button().click()
        summary = yield from finished()
        check_all_below("Unfold in Below scope", summary)
        yield from collapse_island("after Unfold in Below scope")
        select_rows([ISLAND])
        set_scope("selected")
        expand_button().click()
        summary = yield from finished()
        check_all_below("Unfold in Selected scope", summary)
        yield from collapse_island("after Unfold in Selected scope")

        # Editable shortcuts: one per kind of command.
        rebind([("Scene Graph: Unfold All Below", Qt.Key_H, "H"), ("Scene Graph: Fold All Below", Qt.Key_J, "J"),
                ("Scene Graph: Unfold To Component", Qt.Key_L, "L")])
        select_rows([ISLAND])
        focus_tree()
        QTest.keyClick(tree(), Qt.Key_L)
        summary = yield from finished()
        check_to_component("L, bound to Scene Graph: Unfold To Component,", summary)
        yield from check_nothing_loaded("L")
        select_rows([ISLAND])
        focus_tree()
        QTest.keyClick(tree(), Qt.Key_J)
        summary = yield from finished()
        check(summary.startswith("Folded "), "J, bound to Scene Graph: Fold All Below, says what it did (got %r)" % summary)
        check(not opened(BELOW_ISLAND), "J, bound to Scene Graph: Fold All Below, closes every row under the island (open %r)"
              % opened(BELOW_ISLAND))
        select_rows([ISLAND])
        focus_tree()
        QTest.keyClick(tree(), Qt.Key_H)
        summary = yield from finished()
        check_all_below("H, bound to Scene Graph: Unfold All Below,", summary)
        yield from check_nothing_loaded("H")

        # A plain click on an unloaded row's arrow opens and loads it, as without the unfolder.
        QTest.mouseClick(tree().viewport(), Qt.LeftButton, Qt.NoModifier, arrow_point(BERRIES))
        ok = yield ("until", lambda: is_open(BERRIES) and state(BERRIES, False) == STATE_LOADED, POLL_TIMEOUT_S)
        check(ok, "a plain click on the berries' arrow opens and loads them (open %r, state %r)" % (is_open(BERRIES), state(BERRIES)))

        # The wide stage: every row, no payload, and the event loop runs between slices.
        require(view_input(wide), "connect the Viewer to the wide stage")
        ok = yield ("until", lambda: [path_of(i) for i in rows()] == [WIDE], POLL_TIMEOUT_S)
        require(ok, "the panel lists /Wide")
        payloads = ["%s/G%03d/P" % (WIDE, g) for g in range(WIDE_PAYLOADS)]
        fired = []
        select_rows([WIDE])
        set_scope("below")
        ok = yield ("until", lambda: expand_button().isEnabled(), POLL_TIMEOUT_S)
        require(ok, "Unfold is enabled once the wide stage's root is selected")
        expand_button().click()
        QTimer.singleShot(0, lambda: fired.append((expanding(), slices())))
        ok = yield ("until", lambda: bool(fired), POLL_TIMEOUT_S)
        check(ok and fired[0][0], "a timer posted as Unfold All Below starts fires while it runs (got %r)" % (fired,))
        summary = yield from finished(WIDE_TIMEOUT_S)
        check(slices() > 1, "the wide expansion runs in more than one slice (%d)" % slices())
        check(summary == "Unfolded 5,101 rows; 5 unloaded payloads not unfolded", "Unfold All Below on the wide stage says what it did (got %r)" % summary)
        check(states(payloads) == [STATE_UNLOADED] * WIDE_PAYLOADS, "Unfold All Below loads none of the wide stage's payloads (states %r)" % states(payloads))
        check(not opened(payloads), "the wide stage's payload rows stay closed (open %r)" % opened(payloads))
        last = "%s/G%03d/I%02d" % (WIDE, WIDE_GROUPS - 1, WIDE_ROWS - 1)
        check(is_open(last), "the last row of the wide stage is open")
        shot("scene-graph-expand-wide.png")
        select_rows([WIDE])
        collapse_button().click()
        summary = yield from finished(WIDE_TIMEOUT_S)
        check(summary == "Folded 5,101 rows", "Fold All Below on the wide stage says what it did (got %r)" % summary)
        check(not is_open(WIDE) and not is_open(last), "Fold All Below closes the wide stage")

        # Esc stops a long expansion. The rows are read by now and a slice lays nothing out, so a
        # few slices open the whole stage: Esc goes in after the click's own slice, before the
        # event loop runs another, rather than after a sleep the run can outlast. That one slice
        # can open every row and leave only leaf visits, so the check is that the run stops with
        # work left and that the rows open, the rows remembered and the rows reported agree.
        select_rows([WIDE])
        focus_tree()
        remembered_before = int(panel().property("natronSceneGraphUnfoldedCount") or 0)
        expand_button().click()
        running = expanding()
        at_esc = slices()
        check(running, "the wide expansion is still running after its first slice (status %r)" % status())
        QTest.keyClick(tree(), Qt.Key_Escape)
        ok = yield ("until", lambda: not expanding(), POLL_TIMEOUT_S)
        check(ok, "Esc stops the expansion")
        if running:
            yield ("sleep", SETTLE_MS)
            stopped = status()
            match = re.match(r"Stopped\. Unfolded ([\d,]+) rows?(;|$)", stopped)
            check(match is not None, "the status line says the expansion stopped (got %r)" % stopped)
            check(not expanding() and slices() == at_esc,
                  "no slice runs after Esc (%d slices at Esc, %d after)" % (at_esc, slices()))
            reported = int(match.group(1).replace(",", "")) if match else -1
            open_rows = []
            pending = [find(WIDE, False)]
            # tree() and rows() scan every widget of the application; once per row of the wide
            # stage that outlasts the script's timeout.
            t = tree()
            m = model()
            while pending:
                index = pending.pop()
                if not index.isValid():
                    continue
                # Only open rows are read into: a payload row is never fetched, and an open row
                # under a closed one goes uncounted here while it is still remembered.
                if t.isExpanded(index):
                    open_rows.append(path_of(index))
                    pending.extend(m.index(r, 0, index) for r in range(m.rowCount(index)))
            check(0 < reported <= WIDE_OPENED and len(open_rows) == reported,
                  "the rows open after Esc are the %d the run reported opening (%d open)" % (reported, len(open_rows)))
            check(not opened(payloads), "the wide stage's payload rows stay closed after Esc (open %r)" % opened(payloads))
            count = int(panel().property("natronSceneGraphUnfoldedCount") or 0)
            check(count - remembered_before == len(open_rows),
                  "the remembered open rows are the rows open after Esc (%d remembered, %d before the run, %d open)"
                  % (count, remembered_before, len(open_rows)))

        # Showing another node stops an expansion under way.
        select_rows([WIDE])
        expand_button().click()
        running = expanding()
        check(running, "the second wide expansion is running after its first slice (status %r)" % status())
        resets = int(panel().property("natronSceneGraphResetCount") or 0)
        require(view_input(usd), "connect the Viewer back to the island's USDRead")
        ok = yield ("until", lambda: not expanding(), POLL_TIMEOUT_S)
        check(ok, "showing another node stops the expansion")
        left_at = panel().property("natronSceneGraphExpansionLeftAtReset")
        check(left_at is not None and int(left_at) == resets,
              "the switch stops the expansion before the model resets (left at reset %r, %d resets before the switch)" % (left_at, resets))
        check(status() == "", "the switch clears the stopped expansion's status (got %r)" % status())
        # The poll runs on the GUI thread: a long gap between polls is the GUI thread held, not the
        # viewer or the panel slow, and tells the two kinds of stall apart.
        polled = []

        def lists_world():
            polled.append(time.time())
            return [path_of(i) for i in rows()] == [WORLD]

        ok = yield ("until", lists_world, POLL_TIMEOUT_S)
        if not ok:
            gaps = [b - a for a, b in zip(polled, polled[1:])]
            v = view()
            viewer_state = {}
            if v is not None:
                for name in ("natronSceneSyncRequests", "natronSceneComposing", "natronSceneSynced", "natronSceneShown",
                             "natronSceneError", "natronSceneLoadsPending", "natronSceneMainWaitMs", "natronSceneMainWaitMaxMs",
                             "natronSceneSyncedAtMs", "natronSceneRefining", "natronSceneActiveRenderer"):
                    viewer_state[name] = v.property(name)
            panel_state = {}
            for name in ("natronSceneGraphNode", "natronSceneGraphHasScene", "natronSceneGraphSwitching",
                         "natronSceneGraphStageEditCount", "natronSceneGraphStageNotices", "natronSceneGraphUnfolding"):
                panel_state[name] = panel().property(name)
            report("NOTE /World stall: %d polls, longest gap %.2fs, now %d ms; viewer %r; panel %r"
                   % (len(polled), max(gaps) if gaps else 0.0, int(time.time() * 1000), viewer_state, panel_state))
        check(ok, "the panel lists /World again (rows %r, status %r, scene drawn %r)"
              % ([path_of(i) for i in rows()], status(), scene_drawn()))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
