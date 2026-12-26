"""Replace Material from the Scene Graph panel, and the Replace mode of USDAssignMaterial behind it.

Graph: USDRead(a mesh box and a two-face panel bound to a grey material, one panel face bound to a steel
one) -> Viewer1, with the Scene Graph panel docked beside the viewer.

Checks:
  - a prim with no bound material has the row menu's Replace Material entry disabled, and says why;
  - on a Material, on a mesh and on a face subset the entry names the material it replaces, and
    choosing it creates a USDAssignMaterial between the USDRead and the Viewer, in Replace mode with
    Replace Material set to that material, and opens its settings panel; one Undo removes it and
    reconnects the Viewer;
  - with the view framed on the box and nothing selected (a selected prim is drawn highlighted),
    the entry on the box creates the node, its panel opens, and a red USDPreviewSurface connected to
    its Material input retargets both grey bindings: the viewer's centre turns red, and the
    flattened scene binds the box and the panel to /materials/Red while the subset keeps the steel;
  - saved and reloaded, the node is still in Replace mode, the viewer is still red, and the flattened
    scene binds the same way.

Shots: scene_replace_material_panel.png (the USDAssignMaterial panel in Replace mode),
scene_replace_material_before_viewer.png and scene_replace_material_after_viewer.png (the 3D view),
and scene_replace_material_menu.png (the row menu on the box).

The asset is written under $NATRON_GUI_TEST_OUT/work. Run through Tests/gui/run-gui-test.sh.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status
0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
MODE_REPLACE = 1
PATH_ROLE_OFFSET = 1

ASSET = """#usda 1.0
def Xform "Asset"
{
    def Mesh "Box" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5]
        point3f[] points = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1), (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
        rel material:binding = </Asset/Looks/Grey>
    }
    def Mesh "Panel" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4, 4]
        int[] faceVertexIndices = [0, 1, 4, 5, 1, 2, 3, 4]
        point3f[] points = [(3, -1, 0), (4, -1, 0), (5, -1, 0), (5, 1, 0), (4, 1, 0), (3, 1, 0)]
        rel material:binding = </Asset/Looks/Grey>
        def GeomSubset "Half" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            uniform token elementType = "face"
            int[] indices = [1]
            rel material:binding = </Asset/Looks/Steel>
        }
    }
    def Scope "Looks"
    {
        def Material "Grey"
        {
            token outputs:surface.connect = </Asset/Looks/Grey/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
                token outputs:surface
            }
        }
        def Material "Steel"
        {
            token outputs:surface.connect = </Asset/Looks/Steel/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.7, 0.7, 0.8)
                token outputs:surface
            }
        }
    }
}
"""

try:
    from PySide6.QtCore import QItemSelectionModel, QMetaObject, QModelIndex, QPoint, Q_ARG, Qt, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QScrollArea, QTreeView
    from pxr import Usd, UsdShade

    from guitest import OUT, check, class_name, close_all_panels, finish, menu_of, plugin_problem, report, require, run, shot, widgets_of

    PATH_ROLE = Qt.UserRole + PATH_ROLE_OFFSET
    BOX = "/Asset/Box"
    PANEL = "/Asset/Panel"
    HALF = "/Asset/Panel/Half"
    GREY = "/Asset/Looks/Grey"
    STEEL = "/Asset/Looks/Steel"

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    asset_path = os.path.join(work_dir, "replace_material_asset.usda")
    with open(asset_path, "w") as f:
        f.write(ASSET)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(asset_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 240)
    require(viewer.connectInput(0, read), "connect the Viewer to the USDRead")
    probe = make("USDWrite", 300, 240)
    probe.getParam("exportMode").setValue(2)  # flattened
    read_name = read.getScriptName()
    viewer_name = viewer.getScriptName()
    probe_name = probe.getScriptName()

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    _held = []
    counter = [0]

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
        """The tree row of path, walking down from the root; an invalid index while a level is unread."""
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

    def select(path):
        ok = yield ("until", lambda: row_of(path).isValid(), POLL_TIMEOUT_S)
        require(ok, "the tree lists " + path)
        selection = tree().selectionModel()
        selection.clearSelection()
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
        """Opens the tree's row menu on the current selection; the popup, or None."""
        QTimer.singleShot(0, lambda: tree().customContextMenuRequested.emit(QPoint(1, 1)))
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        popup = hold(QApplication.activePopupWidget())
        entries = [a for a in popup.actions() if a.objectName() == "sceneGraphReplaceMaterial"]
        require(len(entries) == 1, "the row menu has one Replace Material entry")
        return popup, entries[0]

    def close_popup(popup):
        QTest.keyClick(popup, Qt.Key_Escape)
        QApplication.processEvents()

    def choose(popup, action):
        popup.setActiveAction(action)
        QTest.keyClick(popup, Qt.Key_Return)
        QApplication.processEvents()

    def replace_nodes():
        return [n for n in app.getChildren() if n.getPluginID() == "USDAssignMaterial"]

    def replace_via_menu(path, material, undo):
        """Selects path, chooses Replace Material from its row menu and checks the node it creates."""
        yield from select(path)
        before = script_names()
        opened = yield from open_row_menu()
        require(opened is not None, "the row menu opens on " + path)
        popup, entry = opened
        check(entry.isEnabled(), "Replace Material is enabled on %s (%r)" % (path, entry.text()))
        check(material in entry.text(), "the entry on %s names %s (%r)" % (path, material, entry.text()))
        report("NOTE entry on %s: %r tooltip %r" % (path, entry.text(), entry.toolTip()))
        if path == BOX:
            shot("scene_replace_material_menu.png")
        choose(popup, entry)
        ok = yield ("until", lambda: len(script_names() - before) > 0, POLL_TIMEOUT_S)
        require(ok, "choosing Replace Material on %s creates a node" % path)
        created = [n for n in app.getChildren() if n.getScriptName() not in before]
        check(len(created) == 1, "one node is created (%r)" % ([n.getScriptName() for n in created],))
        assign = created[0]
        check(assign.getPluginID() == "USDAssignMaterial", "the node is a USDAssignMaterial (%s)" % assign.getPluginID())
        check(int(assign.getParam("mode").getValue()) == MODE_REPLACE, "the node is in Replace mode")
        check(str(assign.getParam("replaceMaterial").getValue()) == material,
              "Replace Material is %s (%r)" % (material, assign.getParam("replaceMaterial").getValue()))
        check(input_name(assign) == read_name, "the node reads the USDRead (%r)" % (input_name(assign),))
        check(input_name(node(viewer_name)) == assign.getScriptName(), "the Viewer shows the node (%r)" % (input_name(node(viewer_name)),))
        ok = yield ("until", lambda: panel_of(assign) is not None, POLL_TIMEOUT_S)
        check(ok, "the entry on %s opens the USDAssignMaterial's settings panel" % path)
        if undo:
            action = edit_menu_action("undo")
            require(action is not None and action.isEnabled(), "an enabled Undo action is in the Edit menu")
            action.trigger()
            QApplication.processEvents()
            ok = yield ("until", lambda: script_names() == before, POLL_TIMEOUT_S)
            check(ok, "one Undo removes the node created from %s (%r)" % (path, sorted(script_names() - before)))
            check(input_name(node(viewer_name)) == read_name, "after Undo the Viewer shows the USDRead again")
        return assign

    def viewer_crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_viewer(name):
        crop = viewer_crop()
        if crop is None:
            return
        path = os.path.join(OUT, name + ".png")
        if crop.save(path):
            report("SHOT " + path)

    def centre_colour():
        """The mean colour of a 9x9 patch at the centre of the scene view."""
        crop = viewer_crop()
        if crop is None:
            return None
        cx, cy = crop.width() // 2, crop.height() // 2
        total = [0, 0, 0]
        for dx in range(-4, 5):
            for dy in range(-4, 5):
                c = crop.pixelColor(cx + dx, cy + dy)
                total[0] += c.red()
                total[1] += c.green()
                total[2] += c.blue()
        return tuple(t // 81 for t in total)

    def clear_scene_selection():
        """The selected prims are drawn highlighted, which would hide their material's colour."""
        t = tree()
        if t is not None:
            t.selectionModel().clearSelection()
        QMetaObject.invokeMethod(view(), "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", []))
        QApplication.processEvents()
        ok = yield ("until", lambda: not view().property("natronSceneSelection"), POLL_TIMEOUT_S)
        require(ok, "the scene view's selection clears (%r)" % (view().property("natronSceneSelection"),))

    def frame_box():
        """Frames the box at the centre of the view: the first framing takes in the panel too, which
        leaves the empty floor between them at the centre."""
        v = view()
        v.setProperty("natronSceneFramedBounds", None)
        v.window().activateWindow()
        v.setFocus()
        QMetaObject.invokeMethod(v, "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", [BOX]))
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_F)
        QApplication.processEvents()
        ok = yield ("until", lambda: view().property("natronSceneFramedBounds") is not None, POLL_TIMEOUT_S)
        require(ok, "the scene view frames the box")
        report("NOTE framed bounds %r" % (view().property("natronSceneFramedBounds"),))
        yield from clear_scene_selection()
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)

    def is_red(c):
        return c is not None and c[0] > c[1] + 40 and c[0] > c[2] + 40

    def read_stage(source):
        """Flattens source to a fresh .usda under the work directory and opens it with pxr."""
        counter[0] += 1
        path = os.path.join(work_dir, "replace_probe%d.usda" % counter[0])
        writer = node(probe_name)
        writer.disconnectInput(0)
        require(writer.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        writer.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(writer, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def bound(stage, path):
        prim = stage.GetPrimAtPath(path)
        if not prim:
            return None
        material = UsdShade.MaterialBindingAPI(prim).ComputeBoundMaterial()[0]
        return str(material.GetPath()) if material else ""

    def check_bindings(stage, label):
        check(stage.GetPrimAtPath("/materials/Red").IsA(UsdShade.Material), label + ": the red material is at /materials/Red")
        check(bound(stage, BOX) == "/materials/Red", label + ": the box is bound to /materials/Red (%r)" % (bound(stage, BOX),))
        check(bound(stage, PANEL) == "/materials/Red", label + ": the panel is bound to /materials/Red (%r)" % (bound(stage, PANEL),))
        check(bound(stage, HALF) == STEEL, label + ": the subset keeps the steel (%r)" % (bound(stage, HALF),))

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

    def steps():
        ok = yield ("until", lambda: scene_drawn(), STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        require(panel() is not None, "the Scene Graph panel exists")
        # A hidden Scene Graph panel defers reading its rows, and the default layout docks it nowhere.
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and row_of("/Asset").isValid(), POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel lists /Asset")
        yield ("sleep", SETTLE_MS)

        yield from select("/Asset")
        opened = yield from open_row_menu()
        require(opened is not None, "the row menu opens on /Asset")
        popup, entry = opened
        check(not entry.isEnabled(), "Replace Material is disabled on /Asset, which has no material")
        check("No material is bound" in entry.toolTip(), "the disabled entry says why (%r)" % (entry.toolTip(),))
        close_popup(popup)

        yield from replace_via_menu(GREY, GREY, True)
        yield from replace_via_menu(HALF, STEEL, True)
        yield from replace_via_menu(PANEL, GREY, True)

        ok = yield ("until", lambda: scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene again after the Undos")
        yield from frame_box()
        before_colour = centre_colour()
        report("NOTE centre colour before: %r" % (before_colour,))
        check(before_colour is not None and abs(before_colour[0] - before_colour[1]) < 25,
              "the box shows grey before (%r)" % (before_colour,))
        save_viewer("scene_replace_material_before_viewer")

        assign = yield from replace_via_menu(BOX, GREY, False)
        assign_name = assign.getScriptName()
        report("NOTE node graph selection after the entry: %r" % ([n.getScriptName() for n in app.getSelectedNodes()],))
        settings = panel_of(assign)
        require(settings is not None, "the USDAssignMaterial's settings panel is open")
        for area in settings.findChildren(QScrollArea):
            content = area.widget()
            if content is not None:
                area.setMinimumHeight(content.sizeHint().height() + 4)
        yield ("sleep", SETTLE_MS)
        settings = panel_of(assign)
        require(settings is not None, "the USDAssignMaterial's settings panel stays open")
        labels = [w.text().rstrip(":") for w in settings.findChildren(QLabel) if w.isVisible()]
        report("NOTE panel labels %r" % (labels,))
        for label in ("Mode", "Replace Material"):
            check(label in labels, "the panel shows %s" % label)
        for label in ("Prim Pattern", "Purpose", "Strength"):
            check(label not in labels, "the panel hides %s in Replace mode" % label)
        shot("scene_replace_material_panel.png")
        settings = None

        red = make("USDPreviewSurface", 250, 120)
        red.getParam("primPath").setValue("/Red")
        red.getParam("diffuseColor").set(0.8, 0.1, 0.1, 1.0)
        red_name = red.getScriptName()
        require(assign.connectInput(1, red), "connect the USDPreviewSurface to the Material input")
        yield from clear_scene_selection()
        ok = yield ("until", lambda: scene_drawn() and is_red(centre_colour()), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        after_colour = centre_colour()
        report("NOTE centre colour after: %r" % (after_colour,))
        check(ok and is_red(after_colour), "the box shows red after the replace (%r)" % (after_colour,))
        check(after_colour != before_colour, "the centre colour changed")
        save_viewer("scene_replace_material_after_viewer")

        stage = read_stage(assign)
        require(stage is not None, "the probe writer flattened the scene")
        check_bindings(stage, "before saving")

        project = os.path.join(work_dir, "replace_material_project.ntpz")
        require(app.saveProjectAs(project), "save the project")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        require(app.loadProject(project) is not None, "reload the project")
        ok = yield ("until", lambda: node(assign_name) is not None and node(viewer_name) is not None, POLL_TIMEOUT_S)
        require(ok, "the reloaded project holds the USDAssignMaterial")
        reloaded = node(assign_name)
        check(int(reloaded.getParam("mode").getValue()) == MODE_REPLACE, "the reloaded node is in Replace mode")
        check(str(reloaded.getParam("replaceMaterial").getValue()) == GREY,
              "the reloaded Replace Material is %s (%r)" % (GREY, reloaded.getParam("replaceMaterial").getValue()))
        check(input_name(reloaded, 1) == red_name, "the reloaded Material input is still connected (%r)" % (input_name(reloaded, 1),))
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the reloaded scene")
        # The reloaded viewer frames the whole stage afresh.
        yield from frame_box()
        ok = yield ("until", lambda: scene_drawn() and is_red(centre_colour()), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        check(ok, "the reloaded box is still red (%r)" % (centre_colour(),))
        stage = read_stage(reloaded)
        require(stage is not None, "the probe writer flattened the reloaded scene")
        check_bindings(stage, "after reloading")
        close_all_panels()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
