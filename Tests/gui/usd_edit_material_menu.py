"""Edit Material from the Scene Graph panel's row menu.

Graph: USDRead(a mesh bound to a MaterialX material, and a prim with no material) -> Viewer1, with
the Scene Graph panel docked beside the viewer.

Checks:
  - the row menu's Edit Material entry is disabled on a prim with no bound material and on two rows,
    and its tooltip says why;
  - on the mesh and on the Material itself the entry names the material, and choosing it creates a
    USDEditMaterial between the USDRead and the Viewer, with Material Path set, its network built and
    its settings panel open;
  - one Undo removes the node and reconnects the Viewer.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
PATH_ROLE_OFFSET = 1
# The Scene Input, the Output and the material's one shader.
BUILT_NODES = 3
BUILT_SHADER = "mtlx_standard_surface"

ASSET = """#usda 1.0
def Xform "Asset"
{
    def Mesh "Body" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5]
        point3f[] points = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1), (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
        rel material:binding = </Asset/Looks/Paint>
    }
    def Xform "Bare"
    {
    }
    def Scope "Looks"
    {
        def Material "Paint"
        {
            token outputs:mtlx:surface.connect = </Asset/Looks/Paint/Surface.outputs:out>
            def Shader "Surface"
            {
                uniform token info:id = "ND_standard_surface_surfaceshader"
                color3f inputs:base_color = (0.8, 0.2, 0.2)
                float inputs:specular_roughness = 0.4
                token outputs:out
            }
        }
    }
}
"""

try:
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, QPoint, Qt, QTimer
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QTreeView

    from guitest import OUT, check, class_name, finish, menu_of, plugin_problem, report, require, run, shot, widgets_of

    PATH_ROLE = Qt.UserRole + PATH_ROLE_OFFSET
    BODY = "/Asset/Body"
    BARE = "/Asset/Bare"
    PAINT = "/Asset/Looks/Paint"

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    asset_path = os.path.join(work_dir, "edit_material_asset.usda")
    with open(asset_path, "w") as f:
        f.write(ASSET)

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.setPosition(0, 0)
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(asset_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 240)
    require(viewer.connectInput(0, read), "connect the Viewer to the USDRead")
    read_name = read.getScriptName()
    viewer_name = viewer.getScriptName()

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def node(name):
        return app.getNode(name)

    def script_names():
        return set(n.getScriptName() for n in app.getChildren())

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def tree():
        p = panel()
        try:
            return hold(p.findChild(QTreeView, "sceneGraphTree")) if p is not None else None
        except RuntimeError:
            return None

    def rows(parent=QModelIndex()):
        t = tree()
        try:
            m = hold(t.model()) if t is not None else None
            if m is None:
                return []
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def row_of(path):
        index = QModelIndex()
        walked = ""
        for name in path.strip("/").split("/"):
            walked += "/" + name
            found = QModelIndex()
            for candidate in rows(index):
                if str(candidate.data(PATH_ROLE)) == walked:
                    found = candidate
                    break
            if not found.isValid():
                return QModelIndex()
            index = found
        return index

    def select(*paths):
        for path in paths:
            ok = yield ("until", lambda p=path: row_of(p).isValid(), POLL_TIMEOUT_S)
            require(ok, "the tree lists " + path)
        selection = tree().selectionModel()
        selection.clearSelection()
        for path in paths:
            index = row_of(path)
            selection.select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
            selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        QApplication.processEvents()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def input_name(n, i=0):
        inp = n.getInput(i) if n is not None else None
        return inp.getScriptName() if inp is not None else None

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and class_name(w) == "Gui":
                return w
        return None

    def edit_menu_action(prefix):
        win = main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def open_row_menu():
        QTimer.singleShot(0, lambda: tree().customContextMenuRequested.emit(QPoint(1, 1)))
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        popup = hold(QApplication.activePopupWidget())
        entries = [a for a in popup.actions() if a.objectName() == "sceneGraphEditMaterial"]
        require(len(entries) == 1, "the row menu has one Edit Material entry")
        return popup, entries[0]

    def close_popup(popup):
        QTest.keyClick(popup, Qt.Key_Escape)
        QApplication.processEvents()

    def choose(popup, action):
        popup.setActiveAction(action)
        QTest.keyClick(popup, Qt.Key_Return)
        QApplication.processEvents()

    def panel_of(n):
        label = n.getLabel()
        for p in widgets_of("NodeSettingsPanel"):
            if not p.isVisible():
                continue
            for w in p.findChildren(QLineEdit) + p.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return p
                except RuntimeError:
                    continue
        return None

    def check_disabled(paths, why):
        yield from select(*paths)
        opened = yield from open_row_menu()
        require(opened is not None, "the row menu opens on " + ", ".join(paths))
        popup, entry = opened
        check(not entry.isEnabled(), "Edit Material is disabled on %s (%r)" % (", ".join(paths), entry.text()))
        check(why in entry.toolTip(), "its tooltip says why (%r)" % (entry.toolTip(),))
        close_popup(popup)

    def edit_via_menu(path):
        yield from select(path)
        before = script_names()
        opened = yield from open_row_menu()
        require(opened is not None, "the row menu opens on " + path)
        popup, entry = opened
        check(entry.isEnabled(), "Edit Material is enabled on %s (%r)" % (path, entry.text()))
        check(PAINT in entry.text(), "the entry on %s names %s (%r)" % (path, PAINT, entry.text()))
        shot("usd_edit_material_menu_%s.png" % path.strip("/").split("/")[-1].lower())
        choose(popup, entry)
        ok = yield ("until", lambda: len(script_names() - before) > 0, POLL_TIMEOUT_S)
        require(ok, "choosing Edit Material on %s creates a node" % path)
        created = [n for n in app.getChildren() if n.getScriptName() not in before]
        check(len(created) == 1, "one node is created (%r)" % ([n.getScriptName() for n in created],))
        edit = created[0]
        check(edit.getPluginID() == "USDEditMaterial", "the node is a USDEditMaterial (%s)" % edit.getPluginID())
        check(str(edit.getParam("materialPath").getValue()) == PAINT,
              "Material Path is %s (%r)" % (PAINT, edit.getParam("materialPath").getValue()))
        check(input_name(edit) == read_name, "the node reads the USDRead (%r)" % (input_name(edit),))
        check(input_name(node(viewer_name)) == edit.getScriptName(), "the Viewer shows the node (%r)" % (input_name(node(viewer_name)),))
        ok = yield ("until", lambda: len(edit.getChildren()) >= BUILT_NODES and BUILT_SHADER in [n.getPluginID() for n in edit.getChildren()], POLL_TIMEOUT_S)
        check(ok, "the network is built (%r)" % ([n.getPluginID() for n in edit.getChildren()],))
        ok = yield ("until", lambda: panel_of(edit) is not None, POLL_TIMEOUT_S)
        check(ok, "the entry on %s opens the USDEditMaterial's settings panel" % path)
        action = edit_menu_action("undo")
        require(action is not None and action.isEnabled(), "an enabled Undo action is in the Edit menu")
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: script_names() == before, POLL_TIMEOUT_S)
        check(ok, "one Undo removes the node created from %s (%r)" % (path, sorted(script_names() - before)))
        check(input_name(node(viewer_name)) == read_name, "after Undo the Viewer shows the USDRead again")

    def steps():
        ok = yield ("until", lambda: scene_drawn(), STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        require(panel() is not None, "the Scene Graph panel exists")
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and row_of("/Asset").isValid(), POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel lists /Asset")
        yield ("sleep", SETTLE_MS)

        yield from check_disabled([BARE], "No material is bound")
        yield from check_disabled([BODY, PAINT], "Select one prim")
        yield from edit_via_menu(BODY)
        yield from edit_via_menu(PAINT)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
