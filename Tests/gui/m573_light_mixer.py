"""M573 - USDLightMixer Node: the mixer table lists the input scene's lights, edits their overrides
undoably, groups selected lights, and selects lights in the viewer.

Graph: USDLight(/lights/key) and USDLight(/lights/fill) -> USDMerge -> USDLightMixer -> Viewer1. A
flattening USDWrite probe reads the mixer's output.

Checks:
 1. The panel's table lists the two lights. Setting key's intensity through the model sets the
    override knob and makes the cell bold; Edit > Undo restores the value and the plain cell.
    Soloing key makes fill invisible in the output; Edit > Undo shows it again.
 2. Selecting both light rows and clicking New Group adds a group row named group1 with the two
    lights under it and authors collection:group1 on /collections over both. Setting the group's
    master intensity to 2 in its cell doubles both lights' output intensity.
 3. Choosing Delete Group from the group row's context menu removes the group row and
    collection:group1, and puts both lights back as top-level rows.
 4. Selecting the fill row selects /lights/fill, and only it, in the viewer.

Screenshots: m573_table.png (the table after the Solo edit), m573_groups.png (the group expanded).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
PANEL_TIMEOUT_S = 20.0
SETTLE_MS = 800

KEY = "/lights/key"
FILL = "/lights/fill"
EXPORT_FLATTENED = 2

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QItemSelectionModel, QMetaObject, QModelIndex, Qt, QTimer
    from PySide6.QtWidgets import (QApplication, QLabel, QLineEdit, QMainWindow, QMenu, QPushButton, QTabBar,
                                   QTreeView)
    from pxr import Usd, UsdGeom

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run

    PATH_ROLE = int(Qt.UserRole) + 1
    GROUP_INDEX_ROLE = int(Qt.UserRole) + 2
    COLUMN_PATH, COLUMN_SOLO, COLUMN_INTENSITY = 0, 4, 5
    CHECKED = 2

    work_dir = os.path.join(gt.OUT, "work", "m573-%d" % int(time.time() * 1000))
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    # Wrappers of widgets looked up in a panel die with a temporary wrapper of the panel.
    held = []

    def make(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    key_light = make("USDLight", 0, 0)
    param(key_light, "primPath").setValue(KEY)
    fill_light = make("USDLight", 300, 0)
    param(fill_light, "primPath").setValue(FILL)
    merge = make("USDMerge", 150, 150)
    require(merge.connectInput(0, key_light), "connect the key light to the merge")
    require(merge.connectInput(1, fill_light), "connect the fill light to the merge")
    mixer = make("USDLightMixer", 150, 300)
    require(mixer.connectInput(0, merge), "connect the merge to the mixer")
    probe = make("USDWrite", 450, 450)
    require(probe.connectInput(0, mixer), "connect the mixer to the probe")
    param(probe, "exportMode").setValue(EXPORT_FLATTENED)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 450)
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, mixer), "connect the Viewer to the mixer")
    counter = [0]

    def read_stage():
        """Flattens the mixer's output to a fresh .usda and opens it with pxr."""
        counter[0] += 1
        path = os.path.join(work_dir, "probe%d.usda" % counter[0])
        param(probe, "filename").setValue(path)
        app.renderBlocking(probe, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def intensity(stage, path):
        prim = stage.GetPrimAtPath(path) if stage is not None else None
        attr = prim.GetAttribute("inputs:intensity") if prim else None
        return attr.Get() if attr else None

    def visibility(stage, path):
        prim = stage.GetPrimAtPath(path) if stage is not None else None
        return UsdGeom.Imageable(prim).ComputeVisibility() if prim else None

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                held.append(w)
                return w
        return None

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().replace("&", "").lower().startswith(prefix):
                        return a
        return None

    def undo():
        a = edit_menu_action("undo")
        if not check(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu"):
            return False
        a.trigger()
        QApplication.processEvents()
        return True

    def graph_view():
        graphs = gt.widgets_of("NodeGraph")
        views = [v for v in graphs if v.isVisible()]
        if views:
            return views[0]
        # A finished render (renderBlocking) leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = graph.parentWidget()
            while pane is not None and gt.class_name(pane) != "TabWidget":
                pane = pane.parentWidget()
            bars = pane.findChildren(QTabBar) if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        return graphs[0] if graphs else None

    def mixer_panel():
        label = mixer.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        held.append(panel)
                        return panel
                except RuntimeError:
                    continue
        return None

    def named(cls, name):
        panel = mixer_panel()
        if panel is None:
            return None
        for w in panel.findChildren(cls, name):
            held.append(w)
            return w
        return None

    def tree():
        return named(QTreeView, "LightMixerTree")

    def status_text():
        label = named(QLabel, "LightMixerStatus")
        return label.text() if label is not None else ""

    def open_panel():
        """Steps that open the mixer's panel; retries once. showSelectedNodeSettingsPanel does
        nothing unless the node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            win = main_window()
            if win is not None:
                win.activateWindow()
                win.raise_()
            app.selectNode(mixer, True)
            QApplication.processEvents()
            view = graph_view()
            if view is not None:
                QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: tree() is not None and tree().isVisible(), PANEL_TIMEOUT_S)
            if ok:
                return True
            report("NOTE the USDLightMixer panel did not open (attempt %d)" % (attempt + 1))
        return False

    def entries():
        """Every row as (path or group name, group index, parent's group index, index path)."""
        out = []
        t = tree()
        if t is None or t.model() is None:
            return out
        model = t.model()

        def walk(parent, parent_group, trail):
            for r in range(model.rowCount(parent)):
                index = model.index(r, 0, parent)
                group = index.data(GROUP_INDEX_ROLE)
                group = -1 if group is None else int(group)
                name = index.data(PATH_ROLE) or index.data(Qt.DisplayRole) or ""
                out.append((name, group, parent_group, trail + [r]))
                walk(index, group, trail + [r])

        walk(QModelIndex(), -1, [])
        return out

    def index_at(trail, column=0):
        t = tree()
        if t is None:
            return None
        model = t.model()
        index = QModelIndex()
        for depth, r in enumerate(trail):
            index = model.index(r, column if depth == len(trail) - 1 else 0, index)
        return index if index.isValid() else None

    def light_row(path, column=0):
        """The first row of the light at path, under a group or not."""
        for name, group, parent_group, trail in entries():
            if name == path and group < 0:
                return index_at(trail, column)
        return None

    def group_row(column=0):
        for name, group, parent_group, trail in entries():
            if group >= 0:
                return index_at(trail, column)
        return None

    def group_members():
        return sorted(name for name, group, parent_group, trail in entries() if parent_group >= 0)

    def listed():
        return "Updating" not in status_text() and light_row(KEY) is not None and light_row(FILL) is not None

    def override_knob(path, attribute):
        for p in mixer.getParams():
            name = p.getScriptName()
            if name.startswith("light") and name.endswith("_lightPath") and p.getValue() == path:
                return mixer.getParam(name[:-len("lightPath")] + attribute)
        return None

    def bold(index):
        font = index.data(Qt.FontRole) if index is not None else None
        return font is not None and font.bold()

    def viewport():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def viewer_selection():
        v = viewport()
        return sorted(str(p) for p in (v.property("natronSceneSelection") or [])) if v is not None else None

    def select_rows(indices):
        t = tree()
        selection = t.selectionModel()
        flags = QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows
        for index in indices:
            selection.select(index, flags)
            flags = QItemSelectionModel.Select | QItemSelectionModel.Rows
        QApplication.processEvents()

    def steps():
        base = read_stage()
        require(base is not None, "the probe writes the mixer's input")
        base_key = intensity(base, KEY)
        base_fill = intensity(base, FILL)
        require(base_key is not None and base_fill is not None,
                "both lights have an input intensity (%r, %r)" % (base_key, base_fill))

        # 1. The table.
        ok = yield from open_panel()
        require(ok, "the USDLightMixer panel opens")
        ok = yield ("until", listed, POLL_TIMEOUT_S)
        require(ok, "the table lists both lights (status %r, rows %r)" % (status_text(), entries()))
        check(len(entries()) == 2, "the table lists exactly two rows (%r)" % entries())

        cell = light_row(KEY, COLUMN_INTENSITY)
        edited = base_key * 3.0 + 1.0
        check(tree().model().setData(cell, edited, Qt.EditRole), "the model takes an intensity edit")
        ok = yield ("until", lambda: override_knob(KEY, "intensity") is not None
                    and abs(override_knob(KEY, "intensity").getValue() - edited) < 1e-6, POLL_TIMEOUT_S)
        knob = override_knob(KEY, "intensity")
        check(ok, "the key light's intensity override is %g (got %r)" % (edited, knob.getValue() if knob else None))
        ok = yield ("until", lambda: listed() and bold(light_row(KEY, COLUMN_INTENSITY)), POLL_TIMEOUT_S)
        check(ok, "the edited intensity cell is bold")
        key_edited = intensity(read_stage(), KEY)
        check(key_edited is not None and abs(key_edited - edited) < 1e-4,
              "the output intensity of key is the edit (%r)" % key_edited)
        graph_view()

        check(undo(), "Edit > Undo runs after the intensity edit")
        ok = yield ("until", lambda: listed() and not bold(light_row(KEY, COLUMN_INTENSITY)), POLL_TIMEOUT_S)
        check(ok, "after undo the intensity cell is not bold")
        key_after = intensity(read_stage(), KEY)
        check(key_after is not None and abs(key_after - base_key) < 1e-4,
              "after undo the output intensity of key is restored (%r, expected %r)" % (key_after, base_key))
        graph_view()

        ok = yield ("until", listed, POLL_TIMEOUT_S)
        check(tree().model().setData(light_row(KEY, COLUMN_SOLO), CHECKED, Qt.CheckStateRole),
              "the model takes a Solo edit")
        ok = yield ("until", lambda: listed() and light_row(KEY, COLUMN_SOLO).data(Qt.CheckStateRole) in
                    (CHECKED, Qt.Checked), POLL_TIMEOUT_S)
        check(ok, "the key light's Solo box is checked")
        soloed = read_stage()
        check(visibility(soloed, FILL) == UsdGeom.Tokens.invisible,
              "soloing key makes fill invisible (%r)" % visibility(soloed, FILL))
        check(visibility(soloed, KEY) == UsdGeom.Tokens.inherited,
              "soloing key keeps key visible (%r)" % visibility(soloed, KEY))
        graph_view()
        yield ("sleep", SETTLE_MS)
        gt.shot("m573_table.png")

        check(undo(), "Edit > Undo runs after the Solo edit")
        ok = yield ("until", lambda: listed() and light_row(KEY, COLUMN_SOLO).data(Qt.CheckStateRole) not in
                    (CHECKED, Qt.Checked), POLL_TIMEOUT_S)
        check(ok, "after undo the key light's Solo box is clear")
        check(visibility(read_stage(), FILL) == UsdGeom.Tokens.inherited, "after undo fill is visible again")
        graph_view()

        # 2. Groups.
        ok = yield ("until", listed, POLL_TIMEOUT_S)
        select_rows([light_row(KEY), light_row(FILL)])
        button = named(QPushButton, "LightMixerNewGroup")
        require(button is not None and button.isEnabled(), "New Group is enabled with two light rows selected")
        button.click()
        QApplication.processEvents()
        ok = yield ("until", lambda: "Updating" not in status_text() and group_row() is not None
                    and group_members() == [FILL, KEY], POLL_TIMEOUT_S)
        check(ok, "a group row holds both lights (rows %r)" % entries())
        group = group_row()
        check(group is not None and group.data(Qt.DisplayRole) == "group1",
              "the group is named group1 (%r)" % (group.data(Qt.DisplayRole) if group is not None else None))

        grouped = read_stage()
        holder = grouped.GetPrimAtPath("/collections") if grouped is not None else None
        check(holder is not None and holder.IsValid(), "the output has /collections")
        if holder is not None and holder.IsValid():
            api = Usd.CollectionAPI(holder, "group1")
            members = sorted(str(p) for p in Usd.CollectionAPI.ComputeIncludedPaths(api.ComputeMembershipQuery(), grouped))
            check(KEY in members and FILL in members, "collection:group1 holds both lights (%r)" % members)
        graph_view()

        ok = yield ("until", lambda: group_row(COLUMN_INTENSITY) is not None, POLL_TIMEOUT_S)
        check(tree().model().setData(group_row(COLUMN_INTENSITY), 2.0, Qt.EditRole),
              "the model takes a master intensity edit")
        doubled = read_stage()
        for path, base_value in ((KEY, base_key), (FILL, base_fill)):
            value = intensity(doubled, path)
            check(value is not None and abs(value - 2.0 * base_value) < 1e-4,
                  "the group doubles the output intensity of %s (%r, expected %r)" % (path, value, 2.0 * base_value))
        graph_view()

        ok = yield ("until", lambda: listed() and group_row() is not None, POLL_TIMEOUT_S)
        tree().expand(group_row())
        QApplication.processEvents()
        check(tree().isExpanded(group_row()), "the group row expands")
        yield ("sleep", SETTLE_MS)
        gt.shot("m573_groups.png")

        # 3. Delete Group from the context menu.
        def choose_delete_group():
            menu = QApplication.activePopupWidget()
            if isinstance(menu, QMenu):
                for a in menu.actions():
                    if a.text() == "Delete Group":
                        a.trigger()
                        menu.close()
                        return
            QTimer.singleShot(50, choose_delete_group)

        def delete_group_from_menu():
            t = tree()
            t.setCurrentIndex(group_row())
            QTimer.singleShot(50, choose_delete_group)
            t.customContextMenuRequested.emit(t.visualRect(group_row()).center())
            QApplication.processEvents()

        delete_group_from_menu()
        ok = yield ("until", lambda: listed() and group_row() is None and light_row(KEY) is not None
                    and light_row(FILL) is not None and group_members() == [], POLL_TIMEOUT_S)
        check(ok, "Delete Group removes the group row and leaves both lights top-level (rows %r)" % entries())
        deleted = read_stage()
        holder = deleted.GetPrimAtPath("/collections") if deleted is not None else None
        has_collection = holder is not None and holder.IsValid() and holder.HasAPI(Usd.CollectionAPI, "group1")
        check(not has_collection, "collection:group1 is gone from /collections")
        graph_view()


        # 4. Viewer selection.
        select_rows([light_row(FILL)])
        ok = yield ("until", lambda: viewer_selection() == [FILL], POLL_TIMEOUT_S)
        check(ok, "selecting the fill row selects only %s in the viewer (%r)" % (FILL, viewer_selection()))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
