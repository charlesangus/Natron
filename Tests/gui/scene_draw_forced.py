"""The Scene Graph's Geometry split button sets the forced geometry states, which the viewer's polygon
budget leaves alone.

Graph: USDRead of a generated scene into Viewer1. The scene is three groups of three 400-face meshes
along the view: /World/Far farthest, /World/Middle, then /World/Near. The script checks:
  - the Geometry button has a menu of the four geometry states, plain Geometry checked, and the row
    menu and the Draw column's editor list the forced states;
  - picking Geometry (Forced) from the button's menu on /World/Far sets it there, and the button
    then names that state;
  - with Polygon Limit below the scene, /World/Far's meshes stay drawn, none demoted, culled or
    fractioned, while meshes of the other groups demote, and the HUD line counts the forced units;
  - a click on the button's main part with /World/Near selected sets Geometry (Forced) there too.

Screenshots for sign-off: scene-draw-forced-menu, scene-draw-forced-column.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
CELLS = 20
MESH_FACES = CELLS * CELLS
GROUPS = [("/World/Far", -40.0), ("/World/Middle", -20.0), ("/World/Near", 0.0)]
PER_GROUP = 3
TOTAL_FACES = len(GROUPS) * PER_GROUP * MESH_FACES
FAR = "/World/Far"
MIDDLE = "/World/Middle"
NEAR = "/World/Near"
DEFAULT_LIMIT = 20000000
DRAW_GEOMETRY = 2
DRAW_GEOMETRY_FORCED = 5
ORIGIN_VIEWER = 0
GEOMETRY_STATES = ["geometry", "geometryLoad", "geometryForced", "geometryLoadForced"]
GEOMETRY_LABELS = ["Geometry", "Geometry (Load Payloads)", "Geometry (Forced)", "Geometry (Load, Forced)"]

try:
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, Qt, QTimer
    from PySide6.QtGui import QAction
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QComboBox, QLabel, QMenu, QToolButton, QTreeView
    from pxr import Gf, Usd, UsdGeom, Vt

    from guitest import OUT, check, finish, menu_of, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    PATH_ROLE = Qt.UserRole + 1
    DRAW_STATE_ROLE = Qt.UserRole + 5
    ORIGIN_ROLE = Qt.UserRole + 7

    def plane(stage, path, cells):
        mesh = UsdGeom.Mesh.Define(stage, path)
        points = []
        for j in range(cells + 1):
            for i in range(cells + 1):
                points.append(Gf.Vec3f(-1.0 + 2.0 * i / cells, 0.0, -1.0 + 2.0 * j / cells))
        counts = []
        indices = []
        for j in range(cells):
            for i in range(cells):
                a = j * (cells + 1) + i
                counts.append(4)
                indices.extend([a, a + 1, a + cells + 2, a + cells + 1])
        mesh.CreatePointsAttr(Vt.Vec3fArray(points))
        mesh.CreateFaceVertexCountsAttr(Vt.IntArray(counts))
        mesh.CreateFaceVertexIndicesAttr(Vt.IntArray(indices))
        mesh.CreateExtentAttr(Vt.Vec3fArray([Gf.Vec3f(-1, 0, -1), Gf.Vec3f(1, 0, 1)]))
        return mesh

    def meshes_of(group):
        return ["%s/M%d" % (group, k) for k in range(PER_GROUP)]

    fixture_dir = os.path.realpath(os.path.join(OUT, "scene_draw_forced"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "forced_scene.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    for group, z in GROUPS:
        UsdGeom.Xform.Define(stage, group)
        for k, path in enumerate(meshes_of(group)):
            plane(stage, path, CELLS).AddTranslateOp().Set(Gf.Vec3d(3.0 * (k - 1), 0.0, z))
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    # Geometry: every group draws its meshes from the start.
    usd.getParam("initialDraw").setValue(3)
    usd.setPosition(0, 0)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)
    require(viewer.getParam("polygonLimit") is not None, "the Viewer has a Polygon Limit knob")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        v = views[0]
        if not v.property("natronSceneRecordBudget"):
            v.setProperty("natronSceneRecordBudget", True)
            v.update()
        return hold(v)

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

    def geometry_button():
        return child(QToolButton, "sceneGraphBulk_geometry")

    def bulk_status():
        label = child(QLabel, "sceneGraphBulkStatus")
        return str(label.text()) if label is not None and label.isVisible() else ""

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

    def draw(path):
        """(state, origin) of path's row in the linked viewer, None when absent."""
        index = find(path)
        if not index.isValid() or index.data(DRAW_STATE_ROLE) is None:
            return None
        return (int(index.data(DRAW_STATE_ROLE)), int(index.data(ORIGIN_ROLE)))

    def set_here(path, wanted):
        return draw(path) == (wanted, ORIGIN_VIEWER)

    def select_rows(paths):
        t = tree()
        t.selectionModel().clearSelection()
        for path in paths:
            index = find(path)
            t.selectionModel().select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
            t.selectionModel().setCurrentIndex(index, QItemSelectionModel.NoUpdate)

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def budget():
        v = view()
        value = v.property("natronSceneBudget") if v is not None else None
        return dict(value) if value else {}

    def hud():
        v = view()
        return str(v.property("natronSceneBudgetHud") or "") if v is not None else ""

    def paths(key):
        return sorted(str(p) for p in (budget().get(key) or []))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def solved():
        b = budget()
        return (int(b.get("serial", 0)) > 0 and int(b.get("serial", 0)) >= int(b.get("requested", 0))
                and not b.get("idlePending", False))

    def frame_all():
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()

    def resolve(label, edit):
        """Runs edit, then waits for the budget it brings to reach the screen."""
        before = int(budget().get("requested", 0))
        edit()
        ok = yield ("until", lambda: int(budget().get("requested", 0)) > before and solved(), POLL_TIMEOUT_S)
        check(ok, "%s: a new budget is solved and applied (%r)" % (label, dict((k, budget().get(k)) for k in
                                                                              ("serial", "requested", "idlePending"))))
        yield settle()

    def redrawn(label, edit):
        """Runs a draw state edit, then waits for the budget the recount brings to reach the screen."""
        before = int(budget().get("serial", 0))
        edit()
        ok = yield ("until", lambda: int(budget().get("serial", 0)) > before and solved(), POLL_TIMEOUT_S)
        check(ok, "%s: the budget is solved again and applied (%r)" % (label, budget().get("serial")))
        yield settle()

    def geometry_menu():
        b = geometry_button()
        return hold(menu_of(b)) if b is not None else None

    def menu_action(name):
        menu = geometry_menu()
        if menu is None:
            return None
        for action in menu.actions():
            if action.objectName() == "sceneGraphGeometry_" + name:
                return hold(action)
        return None

    def row_menu_names(path):
        """The object names of the row menu's Draw State entries on path."""
        found = []

        def read():
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            found.extend(str(a.objectName()) for a in popup.findChildren(QAction)
                         if str(a.objectName()).startswith("sceneGraphDrawState_"))
            popup.close()

        select_rows([path])
        t = tree()
        QTimer.singleShot(300, read)
        t.customContextMenuRequested.emit(t.visualRect(find(path)).center())
        QApplication.processEvents()
        return found

    def editor_labels(path):
        """The labels the Draw column's editor lists on path's row."""
        t = tree()
        m = model()
        column = next((c for c in range(m.columnCount()) if str(m.headerData(c, Qt.Horizontal)) == "Draw State"), -1)
        index = find(path)
        cell = index.siblingAtColumn(column)
        t.edit(cell)
        QApplication.processEvents()
        QApplication.processEvents()
        labels = []
        for combo in t.findChildren(QComboBox, "sceneGraphDrawStateEditor"):
            if combo.isVisible():
                labels = [str(combo.itemText(i)) for i in range(combo.count())]
                combo.hidePopup()
                break
        t.closePersistentEditor(cell)
        t.setFocus()
        QTest.keyClick(t, Qt.Key_Escape)
        QApplication.processEvents()
        return labels

    def shoot_geometry_menu(name):
        """Opens the Geometry button's menu by a right-click and shoots it, triggering nothing."""
        opened = []

        def take():
            popup = QApplication.activePopupWidget()
            opened.append(popup is not None)
            shot(name + ".png")
            for _ in range(4):
                popup = QApplication.activePopupWidget()
                if popup is None:
                    break
                popup.close()

        b = geometry_button()
        QTimer.singleShot(SETTLE_MS, take)
        b.customContextMenuRequested.emit(b.rect().center())
        QApplication.processEvents()
        return opened == [True]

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
        ok = yield ("until", lambda: panel().isVisible() and find(FAR).isValid() and find(NEAR).isValid(), POLL_TIMEOUT_S)
        require(ok, "the panel lists the three groups")
        tree().expand(find("/World"))
        frame_all()
        ok = yield ("until", solved, POLL_TIMEOUT_S)
        require(ok, "the default budget is solved once the camera rests (%r)" % (budget(),))

        section("menus")
        b = geometry_button()
        require(b is not None, "the toolbar has the Geometry button")
        require(child(QToolButton, "sceneGraphBulk_geometryLoad") is None, "no separate Geometry (Load Payloads) button")
        check(b.popupMode() == QToolButton.MenuButtonPopup, "the Geometry button is a split button")
        check(str(b.text()) == "Geometry", "the Geometry button reads Geometry (%r)" % (str(b.text()),))
        menu = geometry_menu()
        require(menu is not None, "the Geometry button has a menu")
        names = [str(a.objectName()) for a in menu.actions()]
        labels = [str(a.text()) for a in menu.actions()]
        check(names == ["sceneGraphGeometry_" + n for n in GEOMETRY_STATES], "the menu lists the four geometry states (%r)" % (names,))
        check(labels == GEOMETRY_LABELS, "the menu entries read %r (%r)" % (GEOMETRY_LABELS, labels))
        checked = [str(a.objectName()) for a in menu.actions() if a.isChecked()]
        check(checked == ["sceneGraphGeometry_geometry"], "plain Geometry is the button's state at launch (%r)" % (checked,))
        check(str(b.property("natronGeometryVariant")) == "geometry", "the button sets geometry (%r)" % (b.property("natronGeometryVariant"),))
        select_rows([FAR])
        ok = yield ("until", lambda: geometry_button().isEnabled(), POLL_TIMEOUT_S)
        check(ok, "the Geometry button is enabled with a row selected")
        check(shoot_geometry_menu("scene-draw-forced-menu"), "a right-click on the Geometry button opens its menu")
        yield settle()
        entries = row_menu_names(MIDDLE)
        check(all(("sceneGraphDrawState_" + n) in entries for n in GEOMETRY_STATES),
              "the row menu lists every geometry state (%r)" % (entries,))
        listed = editor_labels(MIDDLE)
        check(all(label in listed for label in GEOMETRY_LABELS), "the Draw column's editor lists every geometry state (%r)" % (listed,))
        yield settle()

        section("forced from the menu")
        select_rows([FAR])
        yield settle()
        action = menu_action("geometryForced")
        require(action is not None and action.isEnabled(), "the menu has an enabled Geometry (Forced)")
        action.trigger()
        ok = yield ("until", lambda: set_here(FAR, DRAW_GEOMETRY_FORCED), POLL_TIMEOUT_S)
        check(ok, "Geometry (Forced) from the menu sets it on %s (%r)" % (FAR, draw(FAR)))
        # The model reads the rows below /World/Far on its worker, so they appear a little later.
        ok = yield ("until", lambda: all(draw(p) is not None and draw(p)[0] == DRAW_GEOMETRY_FORCED for p in meshes_of(FAR)),
                    POLL_TIMEOUT_S)
        check(ok, "the meshes below %s inherit it (%r)" % (FAR, [draw(p) for p in meshes_of(FAR)]))
        check(set_here(MIDDLE, DRAW_GEOMETRY) or draw(MIDDLE)[0] == DRAW_GEOMETRY, "%s keeps Geometry (%r)" % (MIDDLE, draw(MIDDLE)))
        check(str(geometry_button().property("natronGeometryVariant")) == "geometryForced",
              "the button now sets geometryForced (%r)" % (geometry_button().property("natronGeometryVariant"),))
        # The toolbar's tooltips refresh on the next event loop turn, not inside the pick.
        ok = yield ("until", lambda: "Geometry (Forced)" in str(geometry_button().toolTip()), POLL_TIMEOUT_S)
        check(ok, "the button's tooltip names Geometry (Forced) (%r)" % (str(geometry_button().toolTip()),))
        check("Geometry (Forced) set on 1 row" in bulk_status(), "the status says what the pick did (%r)" % (bulk_status(),))
        yield settle()
        tree().expand(find(FAR))
        yield settle()
        shot("scene-draw-forced-column.png")

        section("budget")
        limit = TOTAL_FACES // 3
        yield from resolve("Polygon Limit %d" % limit, lambda: viewer.getParam("polygonLimit").setValue(limit))
        if not check(int(budget().get("exempt", -1)) == PER_GROUP, "the budget leaves the %d forced meshes alone (%r)" %
                     (PER_GROUP, budget().get("exempt"))):
            yield from redrawn("forced rows reach the budget", lambda: viewer.getParam("polygonLimit").setValue(limit - 1))
        b = budget()
        demoted = paths("demotedPaths")
        culled = paths("culledPaths")
        forced = meshes_of(FAR)
        check(not any(p in demoted or p in culled for p in forced), "no mesh of %s is demoted or culled (%r, %r)" % (FAR, demoted, culled))
        check(any(p in demoted for p in meshes_of(MIDDLE) + meshes_of(NEAR)), "meshes of the other groups demote (%r)" % (demoted,))
        check(int(b.get("exemptFaces", 0)) == PER_GROUP * MESH_FACES, "the forced faces are %d (%r)" % (PER_GROUP * MESH_FACES, b.get("exemptFaces")))
        check(int(b.get("drawn", TOTAL_FACES)) <= int(b.get("limit", 0)), "what counts stays within the limit (%r of %r)" %
              (b.get("drawn"), b.get("limit")))
        expected = "Budget: %d / %d polys, %d demoted, %d culled, %d forced" % (int(b["drawn"]), int(b["limit"]), int(b["demoted"]),
                                                                                int(b["culled"]), PER_GROUP)
        check(hud() == expected, "the HUD line reads %r (%r)" % (expected, hud()))

        section("click sets the last pick")
        select_rows([NEAR])
        ok = yield ("until", lambda: geometry_button().isEnabled(), POLL_TIMEOUT_S)
        check(ok, "the Geometry button is enabled with %s selected" % NEAR)
        geometry_button().click()
        ok = yield ("until", lambda: set_here(NEAR, DRAW_GEOMETRY_FORCED), POLL_TIMEOUT_S)
        check(ok, "a click on the Geometry button sets Geometry (Forced) on %s (%r)" % (NEAR, draw(NEAR)))
        ok = yield ("until", lambda: int(budget().get("exempt", -1)) == 2 * PER_GROUP and solved(), POLL_TIMEOUT_S)
        check(ok, "the budget leaves both forced groups alone (%r)" % (budget().get("exempt"),))
        demoted = paths("demotedPaths")
        check(not any(p in demoted for p in meshes_of(FAR) + meshes_of(NEAR)), "no forced mesh is demoted (%r)" % (demoted,))
        ok = yield ("until", lambda: geometry_button().isChecked(), POLL_TIMEOUT_S)
        check(ok, "the Geometry button shows checked with a Geometry (Forced) row selected")

        viewer.getParam("polygonLimit").setValue(DEFAULT_LIMIT)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
