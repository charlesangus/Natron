"""The prim inspector's compare mode: Compare To and the compared node's stage.

Generates a small city with payloads under $NATRON_GUI_TEST_OUT, read by two USDRead nodes: the
viewer shows the first (A), opened with no payload loaded; no viewer shows the second (B). Checks:
  - the inspector has a Compare To chooser offering None and both nodes, and a Compare Path field;
  - choosing B makes the panel read B's scene into a stage of its own, the inspector compares the
    selected prim's path on it, and B's stage loads no payload, as A has none loaded;
  - loading a building's payload on A loads it on B, and no other;
  - unloading it on A unloads it on B;
  - deleting B turns compare mode off, setting Compare To back to None, with a status message.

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
BLOCK0 = "/World/Block0"
B0 = BLOCK0 + "/B0"
B1 = BLOCK0 + "/B1"

STATE_NONE, STATE_UNLOADED, STATE_LOADING, STATE_LOADED, STATE_FAILED = range(5)


def write_city(directory):
    """Writes the root layer and two payload files, and returns the root's path."""
    payloads = os.path.join(directory, "payloads")
    os.makedirs(payloads, exist_ok=True)

    def building(name, x):
        with open(os.path.join(payloads, name + ".usda"), "w") as f:
            f.write('#usda 1.0\n(\n    defaultPrim = "Building"\n)\n'
                    'def Xform "Building"\n{\n'
                    '    def Cube "Geo"\n    {\n        double size = 1\n'
                    '        double3 xformOp:translate = (%g, 0, 0)\n'
                    '        uniform token[] xformOpOrder = ["xformOp:translate"]\n    }\n}\n' % (x,))
        return '@./payloads/%s.usda@' % name

    def row(prim, arc):
        return '        def Xform "%s" (\n            prepend payload = %s\n        )\n        {\n        }\n' % (prim, arc)

    path = os.path.join(directory, "compare_city.usda")
    with open(path, "w") as f:
        f.write('#usda 1.0\n(\n    defaultPrim = "World"\n    upAxis = "Y"\n)\ndef Xform "World"\n{\n')
        f.write('    def Xform "Block0"\n    {\n')
        f.write(row("B0", building("b0", -2)))
        f.write(row("B1", building("b1", 2)))
        f.write('    }\n}\n')
    return path


try:
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, Qt, QTimer
    from PySide6.QtGui import QAction
    from PySide6.QtWidgets import QApplication, QComboBox, QLabel, QLineEdit, QTreeView

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1
    STATE_ROLE = Qt.UserRole + 3

    fixture_dir = os.path.realpath(os.path.join(OUT, "scene_inspector_compare"))
    scene_path = write_city(fixture_dir)

    usd_a = app.createNode("USDRead")
    require(usd_a is not None, "create the first USDRead", plugin_problem("USDRead"))
    usd_a.getParam("initialDraw").setValue(3)
    usd_a.getParam("filename").setValue(scene_path)
    usd_b = app.createNode("USDRead")
    require(usd_b is not None, "create the second USDRead", plugin_problem("USDRead"))
    usd_b.getParam("filename").setValue(scene_path)
    name_b = usd_b.getScriptName()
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

    def child(cls, name):
        p = panel()
        return hold(p.findChild(cls, name)) if p is not None else None

    def inspector():
        inspectors = widgets_of("ScenePrimInspector")
        return hold(inspectors[0]) if inspectors else None

    def tree():
        return child(QTreeView, "sceneGraphTree")

    def model():
        t = tree()
        return hold(t.model()) if t is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def rows(parent=QModelIndex()):
        m = model()
        if m is None:
            return []
        while m.canFetchMore(parent):
            m.fetchMore(parent)
        return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def find(path):
        """The index of path's row, reading the tree down to it; an invalid index when absent."""
        parent = QModelIndex()
        found = QModelIndex()
        for depth in range(1, path.count("/") + 1):
            prefix = "/" + "/".join(path.strip("/").split("/")[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if path_of(index) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def state(path):
        index = find(path)
        return index.data(STATE_ROLE) if index.isValid() else None

    def opened(*paths):
        """A poll that opens each of paths once the model has read its row, true when all are open."""
        def step():
            for path in paths:
                index = find(path)
                if not index.isValid():
                    return False
                tree().expand(index)
            return True
        return step

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def select_rows(paths):
        t = tree()
        t.selectionModel().clearSelection()
        for path in paths:
            index = find(path)
            t.selectionModel().select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
            t.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def row_menu(paths, action_name):
        """Opens the row menu on paths and triggers action_name in it or its submenus."""
        def act():
            menu = QApplication.activePopupWidget()
            if menu is None:
                return
            for action in menu.findChildren(QAction):
                if action.objectName() == action_name:
                    action.trigger()
                    break
            menu.close()

        select_rows(paths)
        pos = tree().visualRect(find(paths[-1])).center()
        QTimer.singleShot(200, act)
        tree().customContextMenuRequested.emit(pos)
        QApplication.processEvents()

    def compare_rules():
        """The compared stage's load rules, as {path: rule}."""
        p = panel()
        rules = {}
        for entry in (p.property("natronSceneGraphCompareLoadRules") or []):
            path, _, rule = str(entry).partition("=")
            rules[path] = rule
        return rules

    def loaded_on_b(path):
        """Whether the rule of path's nearest listed ancestor, or its own, includes its payload."""
        rules = compare_rules()
        parts = path.strip("/").split("/")
        for depth in range(len(parts), -1, -1):
            probe = "/" + "/".join(parts[:depth])
            if probe in rules:
                return rules[probe] != "none"
        return False

    def in_step():
        return bool(panel().property("natronSceneGraphCompareLoadsInStep"))

    def compare_state():
        p = panel()
        i = inspector()
        return {
            "panelNode": p.property("natronSceneGraphCompareNode"),
            "inspectorNode": i.property("natronSceneGraphInspectorCompareNode"),
            "path": i.property("natronSceneGraphInspectorComparePath"),
            "status": i.property("natronSceneGraphInspectorCompareStatus"),
            "composes": p.property("natronSceneGraphCompareComposeCount"),
            "rules": p.property("natronSceneGraphCompareLoadRules"),
            "wanted": p.property("natronSceneGraphCompareWantedRules"),
        }

    def steps():
        require(viewer.connectInput(0, usd_a), "connect the Viewer to the first USDRead")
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
        ok = yield ("until", lambda: opened(WORLD, BLOCK0)() and find(B0).isValid() and find(B1).isValid(), POLL_TIMEOUT_S)
        require(ok, "the block's rows open and list its buildings")
        check(state(B0) == STATE_UNLOADED and state(B1) == STATE_UNLOADED, "both buildings start unloaded on A")

        # The compare row.
        require(inspector() is not None, "the panel has an inspector")
        chooser = hold(inspector().findChild(QComboBox, "sceneGraphInspectorCompareNode"))
        path_field = hold(inspector().findChild(QLineEdit, "sceneGraphInspectorComparePath"))
        require(chooser is not None, "the inspector has a Compare To chooser")
        check(path_field is not None and path_field.text() == "", "the inspector has an empty Compare Path field")
        check(chooser.currentIndex() == 0 and chooser.currentText() == "None", "Compare To starts at None (got %r)" % (chooser.currentText(),))
        check(not panel().property("natronSceneGraphCompareNode"), "nothing is compared at first")
        chooser.showPopup()
        offered = [chooser.itemText(i) for i in range(chooser.count())]
        chooser.hidePopup()
        check(offered[:1] == ["None"] and usd_a.getScriptName() in offered and name_b in offered,
              "Compare To offers None and both scene nodes (got %r)" % (offered,))

        # Choosing B.
        select_rows([B0])
        index = chooser.findData(name_b)
        require(index > 0, "Compare To lists the second USDRead")
        chooser.setCurrentIndex(index)
        ok = yield ("until", lambda: panel().property("natronSceneGraphCompareNode") == name_b
                    and (panel().property("natronSceneGraphCompareComposeCount") or 0) > 0 and in_step(), POLL_TIMEOUT_S)
        check(ok, "choosing B reads its scene into a stage of the panel's own (state %r)" % (compare_state(),))
        check(inspector().property("natronSceneGraphInspectorCompareNode") == name_b,
              "the inspector compares with B (got %r)" % (inspector().property("natronSceneGraphInspectorCompareNode"),))
        check(inspector().property("natronSceneGraphInspectorComparePath") == B0,
              "with Compare Path empty the selected prim's path is compared (got %r)" % (inspector().property("natronSceneGraphInspectorComparePath"),))
        check(not inspector().property("natronSceneGraphInspectorCompareStatus"),
              "B's first read leaves no status message (got %r)" % (inspector().property("natronSceneGraphInspectorCompareStatus"),))
        check(not loaded_on_b(B0) and not loaded_on_b(B1), "B's stage loads no payload A has not loaded (rules %r)" % (compare_rules(),))
        yield ("sleep", SETTLE_MS)
        shot("scene-inspector-compare-chosen.png")

        # Loading on A loads on B.
        tree().expand(find(B0))
        ok = yield ("until", lambda: state(B0) == STATE_LOADED, POLL_TIMEOUT_S)
        check(ok, "twirling B0 loads its payload on A (state %r)" % (state(B0),))
        ok = yield ("until", lambda: loaded_on_b(B0) and in_step(), POLL_TIMEOUT_S)
        check(ok, "loading B0 on A loads it on B (state %r)" % (compare_state(),))
        check(not loaded_on_b(B1), "B loads no other payload (rules %r)" % (compare_rules(),))
        check(state(B1) == STATE_UNLOADED, "A's other building stays unloaded")

        # Unloading on A unloads on B.
        row_menu([B0], "sceneGraphUnload")
        ok = yield ("until", lambda: state(B0) == STATE_UNLOADED, POLL_TIMEOUT_S)
        check(ok, "Unload unloads B0 on A (state %r)" % (state(B0),))
        ok = yield ("until", lambda: not loaded_on_b(B0) and in_step(), POLL_TIMEOUT_S)
        check(ok, "unloading B0 on A unloads it on B (state %r)" % (compare_state(),))

        # Deleting B.
        usd_b.destroy()
        ok = yield ("until", lambda: not panel().property("natronSceneGraphCompareNode")
                    and not inspector().property("natronSceneGraphInspectorCompareNode"), POLL_TIMEOUT_S)
        check(ok, "deleting B turns compare mode off (state %r)" % (compare_state(),))
        check(chooser.currentIndex() == 0, "Compare To is back at None (got %r)" % (chooser.currentText(),))
        status = str(inspector().property("natronSceneGraphInspectorCompareStatus") or "")
        check(name_b in status and "deleted" in status, "a status message says B was deleted (got %r)" % (status,))
        label = hold(inspector().findChild(QLabel, "sceneGraphInspectorCompareStatus"))
        check(label is not None and label.isVisible() and label.text() == status, "the status message shows under the compare row")
        check(not inspector().property("natronSceneGraphInspectorComparePath"), "nothing is compared any more")
        yield ("sleep", SETTLE_MS)
        shot("scene-inspector-compare-deleted.png")
        report("NOTE compare state at the end %r" % (compare_state(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
