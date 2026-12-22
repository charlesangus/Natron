"""The prim inspector's compare mode: Compare To and the compared node's stage.

Generates a small city with payloads under $NATRON_GUI_TEST_OUT, read by two USDRead nodes: the
viewer shows the first (A), opened with no payload loaded; no viewer shows the second (B). Checks:
  - the inspector has a Compare To chooser offering None and both nodes, and a Compare Path field;
  - choosing B makes the panel read B's scene into a stage of its own, the inspector compares the
    selected prim's path on it, and B's stage loads no payload, as A has none loaded;
  - loading a building's payload on A loads it on B, and no other;
  - unloading it on A unloads it on B;
  - deleting B turns compare mode off, setting Compare To back to None, with a status message;
  - with the viewer on a USDSphere and Compare To on a USDSetAttribute below it setting radius,
    Attributes shows Value A and Value B, only the radius row is marked, and Differences Only
    leaves that one row; the Composition tab, which does not compare, carries the note saying so;
  - a Compare Path naming no prim reads "no prim" in every row's Value B and marks every row;
  - comparing with a USDRead that has no file, so no stage, leaves Value B blank and marks nothing.
Screenshots: scene_inspector_compare.png, the compare view with the radius row marked, and
scene_inspector_compare_differences_only.png, the same with Differences Only on.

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
    from PySide6.QtWidgets import (QApplication, QCheckBox, QComboBox, QLabel, QLineEdit, QSplitter,
                               QTabWidget, QTreeView)

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1
    STATE_ROLE = Qt.UserRole + 3
    DIFFERS_ROLE = Qt.UserRole + 1
    ATTRIBUTES = "sceneGraphAttributes"
    COMPARED_ATTRIBUTE_HEADERS = ["Attribute", "Type", "Value A", "Authored By A", "Value B", "Authored By B"]
    VALUE_B = 4
    MISSING_PRIM = "/NoSuchPrim"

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

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    sphere = app.createNode("USDSphere")
    require(sphere is not None, "create USDSphere", plugin_problem("USDSphere"))
    set_radius = app.createNode("USDSetAttribute")
    require(set_radius is not None, "create USDSetAttribute", plugin_problem("USDSetAttribute"))
    require(set_radius.connectInput(0, sphere), "connect the USDSetAttribute to the USDSphere")
    sphere_prim = str(sphere.getParam("primPath").getValue())
    set_radius.getParam("primPattern").setValue(sphere_prim)
    set_radius.getParam("attributeName").setValue("radius")
    require(set_choice(set_radius.getParam("valueType"), "double"), "the Value Type menu offers double")
    set_radius.getParam("value").setValue(2.0)
    name_set = set_radius.getScriptName()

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

    def view_input(node):
        """Points the viewer's input 0 at node: connectInput refuses an input that is already connected."""
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def attributes_model():
        v = hold(inspector().findChild(QTreeView, ATTRIBUTES))
        return hold(v.model()) if v is not None else None

    def headers():
        m = attributes_model()
        if m is None:
            return []
        return [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]

    def attribute_rows():
        """The Attributes rows shown, each (every column's text, whether it is marked as differing)."""
        m = attributes_model()
        if m is None:
            return []
        result = []
        for r in range(m.rowCount()):
            cells = [m.index(r, c).data() for c in range(m.columnCount())]
            result.append((["" if c is None else str(c) for c in cells], bool(m.index(r, 0).data(DIFFERS_ROLE))))
        return result

    def marked_names():
        return [cells[0] for cells, marked in attribute_rows() if marked]

    def settled_on(path):
        i = inspector()
        return str(i.property("natronSceneGraphInspectorPath")) == path and not i.property("natronSceneGraphInspectorBusy")

    def compared_radius_shown():
        rows_now = attribute_rows()
        radius = [cells for cells, _ in rows_now if cells[0] == "radius"]
        return (settled_on(sphere_prim) and headers() == COMPARED_ATTRIBUTE_HEADERS and len(radius) == 1
                and radius[0][VALUE_B] not in ("", "no prim") and len(rows_now) > 1)

    def missing_prim_shown():
        rows_now = attribute_rows()
        return (settled_on(sphere_prim) and inspector().property("natronSceneGraphInspectorComparePath") == MISSING_PRIM
                and len(rows_now) > 1 and all(cells[VALUE_B] == "no prim" for cells, _ in rows_now))

    def enlarge_inspector_pane():
        """Gives the inspector nearly all of the window; returns the splitter sizes to restore."""
        win = inspector().window()
        win.resize(1920, 1080)
        QApplication.processEvents()
        saved = []
        child = inspector()
        while child is not None and child is not win:
            parent = child.parentWidget()
            if isinstance(parent, QSplitter):
                index = parent.indexOf(child)
                saved.append((parent, parent.sizes()))
                parent.setSizes([4000 if i == index else 1 for i in range(parent.count())])
            child = parent
        QApplication.processEvents()
        return saved

    def show_radius_row():
        """Scrolls the marked radius row into view, unselected, with the columns as the widget sizes them."""
        v = hold(inspector().findChild(QTreeView, ATTRIBUTES))
        v.selectionModel().clearSelection()
        m = attributes_model()
        for r in range(m.rowCount()):
            if m.index(r, 0).data() == "radius":
                v.scrollTo(m.index(r, 0), QTreeView.PositionAtCenter)
                break
        QApplication.processEvents()

    def sphere_section():
        """Compares the sphere with the USDSetAttribute below it, then with a prim B lacks."""
        require(view_input(sphere), "switch the Viewer to the USDSphere")
        sphere_root = "/" + sphere_prim.strip("/").split("/")[0]
        ok = yield ("until", lambda: sphere_root in [path_of(i) for i in rows()], POLL_TIMEOUT_S)
        require(ok, "the panel lists the sphere's scene (got %r)" % ([path_of(i) for i in rows()],))
        ok = yield ("until", lambda: find(sphere_prim).isValid(), POLL_TIMEOUT_S)
        require(ok, "the tree lists the sphere %s" % (sphere_prim,))
        select_rows([sphere_prim])
        hold(inspector().findChild(QTabWidget, "sceneGraphInspectorTabs")).setCurrentIndex(0)

        chooser = hold(inspector().findChild(QComboBox, "sceneGraphInspectorCompareNode"))
        path_field = hold(inspector().findChild(QLineEdit, "sceneGraphInspectorComparePath"))
        differences_only = hold(inspector().findChild(QCheckBox, "sceneGraphInspectorDifferencesOnly"))
        require(differences_only is not None, "the compare row has a Differences Only toggle")
        check(not differences_only.isEnabled(), "Differences Only is disabled while nothing is compared")
        chooser.showPopup()
        chooser.hidePopup()
        index = chooser.findData(name_set)
        require(index > 0, "Compare To lists the USDSetAttribute")
        chooser.setCurrentIndex(index)
        ok = yield ("until", lambda: panel().property("natronSceneGraphCompareNode") == name_set
                    and (panel().property("natronSceneGraphCompareComposeCount") or 0) > 0, POLL_TIMEOUT_S)
        check(ok, "choosing the USDSetAttribute reads its scene (state %r)" % (compare_state(),))
        check(differences_only.isEnabled(), "Differences Only is enabled while comparing")
        ok = yield ("until", compared_radius_shown, POLL_TIMEOUT_S)
        check(ok, "Attributes shows Value A and Value B with B's radius (headers %r, rows %r)" % (headers(), attribute_rows()[:12]))
        report("NOTE compared sphere attributes: %r" % (attribute_rows()[:16],))
        check(marked_names() == ["radius"], "only the radius row is marked (got %r)" % (marked_names(),))
        radius = [cells for cells, _ in attribute_rows() if cells[0] == "radius"]
        check(bool(radius) and radius[0][2] != radius[0][VALUE_B], "radius reads differently on each side (got %r)" % (radius,))
        note = hold(inspector().findChild(QLabel, "sceneGraphInspectorCompareNote"))
        check(note is not None and not note.isVisible(), "Attributes compares, so no note says it does not")
        saved_panes = enlarge_inspector_pane()
        yield ("sleep", SETTLE_MS)
        show_radius_row()
        attributes_view = hold(inspector().findChild(QTreeView, ATTRIBUTES))
        header = attributes_view.header()
        value_b_end = header.sectionViewportPosition(VALUE_B) + header.sectionSize(VALUE_B)
        check(value_b_end <= attributes_view.viewport().width(),
              "Value B fits in the Attributes viewport beside Value A (ends at %d of %d, widths %r)"
              % (value_b_end, attributes_view.viewport().width(), [header.sectionSize(c) for c in range(header.count())]))
        shot("scene_inspector_compare.png")

        differences_only.setChecked(True)
        QApplication.processEvents()
        show_radius_row()
        shot("scene_inspector_compare_differences_only.png")
        for splitter, sizes in saved_panes:
            splitter.setSizes(sizes)
        QApplication.processEvents()
        check(bool(inspector().property("natronSceneGraphInspectorDifferencesOnly")), "the inspector publishes Differences Only")
        shown = attribute_rows()
        check(len(shown) == 1 and shown[0][0][0] == "radius", "Differences Only leaves the radius row alone (got %r)" % (shown,))

        tabs = hold(inspector().findChild(QTabWidget, "sceneGraphInspectorTabs"))
        for i in range(tabs.count()):
            if tabs.tabText(i) == "Composition":
                tabs.setCurrentIndex(i)
                break
        QApplication.processEvents()
        check(note.isVisible() and "does not compare" in note.text(), "the Composition tab notes that it does not compare (got %r)" % (note.text(),))
        tabs.setCurrentIndex(0)
        QApplication.processEvents()
        check(not note.isVisible(), "back on Attributes the note goes")

        # B lacks the prim.
        path_field.setText(MISSING_PRIM)
        path_field.editingFinished.emit()
        ok = yield ("until", missing_prim_shown, POLL_TIMEOUT_S)
        check(ok, "with B lacking the prim every Value B reads no prim (rows %r)" % (attribute_rows()[:12],))
        rows_now = attribute_rows()
        check(bool(rows_now) and all(marked for _, marked in rows_now), "every row is marked when B lacks the prim")
        check(any(cells[2] for cells, _ in rows_now), "A's values still show")

        differences_only.setChecked(False)
        path_field.setText("")
        path_field.editingFinished.emit()
        yield ("sleep", SETTLE_MS)

        # B's node fails, so B has no stage.
        no_file = app.createNode("USDRead")
        require(no_file is not None, "create a USDRead with no file", plugin_problem("USDRead"))
        name_no_file = no_file.getScriptName()
        chooser.showPopup()
        chooser.hidePopup()
        index = chooser.findData(name_no_file)
        require(index > 0, "Compare To lists the USDRead with no file")
        chooser.setCurrentIndex(index)

        def no_stage_shown():
            rows_now = attribute_rows()
            status = str(inspector().property("natronSceneGraphInspectorCompareStatus") or "")
            return (settled_on(sphere_prim) and inspector().property("natronSceneGraphInspectorCompareNode") == name_no_file
                    and "failed" in status and headers() == COMPARED_ATTRIBUTE_HEADERS and len(rows_now) > 1
                    and all(cells[VALUE_B] == "" for cells, _ in rows_now))

        ok = yield ("until", no_stage_shown, POLL_TIMEOUT_S)
        check(ok, "with B's node failed every Value B is blank (state %r, rows %r)" % (compare_state(), attribute_rows()[:12]))
        rows_now = attribute_rows()
        check(not any(marked for _, marked in rows_now), "nothing is marked while B has no stage (got %r)" % (marked_names(),))
        check(any(cells[2] for cells, _ in rows_now), "A's values show while B has no stage")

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

        yield from sphere_section()
        report("NOTE compare state at the end %r" % (compare_state(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
