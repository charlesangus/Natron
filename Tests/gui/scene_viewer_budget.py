"""The 3D viewer's polygon budget demotes the farthest units to budget boxes once the camera rests.

Graph: USDRead of a generated scene into Viewer1, drawn Full under Storm. The scene is a 5 x 5 grid of
400-face meshes and one PointInstancer of 50 instances of a 100-face mesh, 15,000 faces in all. The
view's natronSceneBudget property publishes what the applied budget did (counts, the camera it was
solved for, the demoted, culled and fractioned units while natronSceneRecordBudget is set), and
natronSceneBoxes lists the budget boxes drawn while natronSceneRecordBoxes is set. The script checks:
  - with the default limit nothing is demoted, and the budget applies to Storm's filter;
  - a lower Polygon Limit demotes the farthest units first, and leaves at most the limit drawn;
  - Count Whole Scene counts the units outside the view too;
  - Cull Distance culls the units beyond it, and draws no budget box for them;
  - the instances Fraction Distance turns into budget boxes are the same from two cameras;
  - each Budget Boxes value draws its kind of budget box, or nothing for Off, with one screenshot each;
  - the HUD line reads the budget's numbers, and names a unit that alone exceeds the limit;
  - a click on a budget box selects its prim;
  - a row set to Full is demoted like any other;
  - moving the camera holds the applied budget, which changes once the camera rests;
  - the Polygon Budget submenu edits the Viewer's knobs, and Edit > Undo takes an edit back;
  - turning the budget off restores every unit and hides the HUD line;
  - on a second scene, pruned to an instanceable prim whose payload holds a mesh and two point
    instancers, Load All then Hidden on each part of the instance hides that part alone, with no
    instance masked, and clearing the rows gives back the first image exactly;
  - on a third scene of many payloads, Load All under a Polygon Limit the first chunk reaches
    stops loading, says so on the HUD, and a limit high enough loads the rest; Load To Component
    stops there too, and loading again goes past it;
  - on a fourth scene of twelve load chunks, counting the whole scene under a low Polygon Limit,
    the houses each load chunk brings in are drawn as budget boxes while the budget holds them
    back, the stale cue names the work at the view's top right while the loads run and goes once
    the view is current, Load All ends with part of the scene drawn as budget boxes, and Load All, framing the scene and a
    Hidden row set and cleared each end with nothing held back, budget boxes that went out at most
    once, and no budget applied nor Storm frame rendered once settled;
  - on a fifth scene of instanceable elements whose payload holds a nested payload, Load All counts
    the faces of every instance, and once the camera rests, after Hidden on each element and after
    unloading, no held box is left.

Screenshots for sign-off: scene-budget-none, scene-budget-boxes-box-wire,
scene-budget-boxes-box-shaded, scene-budget-boxes-marker, scene-budget-boxes-off,
scene-budget-menu, scene-budget-off, scene-budget-instance-shown, scene-budget-instance-xg-hidden,
scene-budget-loading-stopped, scene-budget-city-loaded.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
GRID = 5
GRID_SPACING = 3.0
GRID_CELLS = 20
INSTANCES = 50
INSTANCE_SPACING = 2.5
INSTANCE_Z = -20.0
INSTANCE_CELLS = 10
MESH_FACES = GRID_CELLS * GRID_CELLS
INSTANCE_FACES = INSTANCE_CELLS * INSTANCE_CELLS
TOTAL_FACES = GRID * GRID * MESH_FACES + INSTANCES * INSTANCE_FACES
DEFAULT_LIMIT = 10000000
DEFAULT_LOAD_LIMIT = 200000000
# The frames from the camera's last move to the first drawn with the budget solved for its stop: the
# move's own, any the renderer takes to converge, and the budget's.
STOP_FRAMES = 10
# The camera rests once no new camera frame comes for twice the average gap between them, held to
# 60-250 ms; steps this far apart stay under the floor, and this many outlast the ceiling.
IDLE_MAX_MS = 250
MOVE_STEP_MS = 20
MOVE_STEPS = 21
# Every unit is a 2 x 2 plane; its bounds reach this far from its centre.
UNIT_RADIUS = math.sqrt(2.0)
# Within this fraction of the demotion distance a unit keeps its previous decision, so after a camera
# move a demoted unit may sit this much nearer than the distance and a kept one this much farther.
BUDGET_BAND = 0.05
INSTANCER = "/World/Inst"
PROTOTYPE = "/World/Inst/Protos/Tile"
BUDGET_BOXES = [("box-wire", 0), ("box-shaded", 1), ("marker", 2), ("off", 3)]

try:
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QImage, QMouseEvent, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QDoubleSpinBox, QMainWindow, QWidget, QWidgetAction
    from pxr import Gf, Kind, Sdf, Usd, UsdGeom, Vt

    import NatronEngine

    from guitest import (OUT, check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot,
                         viewer_up, widgets_of)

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

    def mesh_path(i, j):
        return "/World/Grid/M%d_%d" % (i, j)

    # The centre of every unit, an instance named "instancer[index]".
    CENTRES = {}
    for i in range(GRID):
        for j in range(GRID):
            CENTRES[mesh_path(i, j)] = (i * GRID_SPACING, 0.0, -j * GRID_SPACING)
    for k in range(INSTANCES):
        CENTRES["%s[%d]" % (INSTANCER, k)] = (k * INSTANCE_SPACING - 30.0, 0.0, INSTANCE_Z)

    fixture_dir = os.path.realpath(os.path.join(OUT, "scene_viewer_budget"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "budget_scene.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Xform.Define(stage, "/World/Grid")
    for i in range(GRID):
        for j in range(GRID):
            m = plane(stage, mesh_path(i, j), GRID_CELLS)
            m.AddTranslateOp().Set(Gf.Vec3d(*CENTRES[mesh_path(i, j)]))
    instancer = UsdGeom.PointInstancer.Define(stage, INSTANCER)
    plane(stage, PROTOTYPE, INSTANCE_CELLS)
    instancer.CreatePrototypesRel().SetTargets([Sdf.Path(PROTOTYPE)])
    instancer.CreateProtoIndicesAttr(Vt.IntArray([0] * INSTANCES))
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(*CENTRES["%s[%d]" % (INSTANCER, k)]) for k in range(INSTANCES)]))
    stage.GetRootLayer().Save()
    stage = None

    # /World/Island/Mountain is instanceable and loads its geometry through a payload, so its parts
    # are instance proxies that Hydra draws under a prototype, not at their own paths.
    MOUNTAIN = "/World/Island/Mountain"
    MOUNTAIN_PARTS = ["%s/geometry/%s" % (MOUNTAIN, name) for name in ("main", "xgFoliage", "xgPalms")]
    instance_scene_path = os.path.join(fixture_dir, "budget_instance_scene.usda")
    stage = Usd.Stage.CreateNew(instance_scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    stage.CreateClassPrim("/MountainAsset")
    UsdGeom.Xform.Define(stage, "/MountainAsset/geometry")
    plane(stage, "/MountainAsset/geometry/main", 4)
    for name, x in (("xgFoliage", -4.0), ("xgPalms", 4.0)):
        bundle = UsdGeom.PointInstancer.Define(stage, "/MountainAsset/geometry/" + name)
        leaf = "/MountainAsset/geometry/%s/Protos/Leaf" % name
        plane(stage, leaf, 2)
        bundle.CreatePrototypesRel().SetTargets([Sdf.Path(leaf)])
        bundle.CreateProtoIndicesAttr(Vt.IntArray([0, 0]))
        bundle.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(x, 0.0, 0.0), Gf.Vec3f(x, 0.0, -3.0)]))
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Xform.Define(stage, "/World/Island")
    mountain = UsdGeom.Xform.Define(stage, MOUNTAIN).GetPrim()
    mountain.GetPayloads().AddInternalPayload(Sdf.Path("/MountainAsset"))
    mountain.SetInstanceable(True)
    plane(stage, "/World/Elsewhere", 4).AddTranslateOp().Set(Gf.Vec3d(0.0, 0.0, 20.0))
    stage.GetRootLayer().Save()
    stage = None

    # More payloads than one load chunk takes, so that a low limit stops Load All part way.
    TOWN_HOUSES = 48
    HOUSE_FACES = 16
    town_scene_path = os.path.join(fixture_dir, "budget_town_scene.usda")
    stage = Usd.Stage.CreateNew(town_scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    stage.CreateClassPrim("/House")
    plane(stage, "/House/Geo", 4)
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Xform.Define(stage, "/World/Town")
    for k in range(TOWN_HOUSES):
        house = UsdGeom.Xform.Define(stage, "/World/Town/H%d" % k)
        house.AddTranslateOp().Set(Gf.Vec3d(3.0 * (k % 8), 0.0, 3.0 * (k // 8)))
        house.GetPrim().GetPayloads().AddInternalPayload(Sdf.Path("/House"))
        # For Load To Component, which walks down to the houses.
        Usd.ModelAPI(house.GetPrim()).SetKind(Kind.Tokens.component)
    stage.GetRootLayer().Save()
    stage = None

    # Twelve load chunks, so that what a long load and the budget do to the frames can be counted.
    CITY_HOUSES = 192
    city_scene_path = os.path.join(fixture_dir, "budget_city_scene.usda")
    stage = Usd.Stage.CreateNew(city_scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    stage.CreateClassPrim("/House")
    plane(stage, "/House/Geo", 4)
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Xform.Define(stage, "/World/City")
    for k in range(CITY_HOUSES):
        house = UsdGeom.Xform.Define(stage, "/World/City/H%d" % k)
        house.AddTranslateOp().Set(Gf.Vec3d(3.0 * (k % 16), 0.0, 3.0 * (k // 16)))
        house.GetPrim().GetPayloads().AddInternalPayload(Sdf.Path("/House"))
    stage.GetRootLayer().Save()
    stage = None

    # Instanceable elements whose payload is on the instance and whose prototype holds a payload of
    # its own, so that the water loads with the instance's descendants once the instance is loaded.
    SEA_INSTANCES = 3
    WATER_CELLS = 4
    WATER_FACES = WATER_CELLS * WATER_CELLS
    SEA_ELEMENTS = ["/World/Sea/E%d" % k for k in range(SEA_INSTANCES)]
    water_path = os.path.join(fixture_dir, "budget_sea_water.usda")
    stage = Usd.Stage.CreateNew(water_path)
    # The mesh sits below the payload's root: the Xform the element authors at the payloaded prim
    # is a stronger opinion than the payload's own type, so a Mesh root would compose as an Xform.
    UsdGeom.Xform.Define(stage, "/Water")
    plane(stage, "/Water/surface", WATER_CELLS)
    stage.SetDefaultPrim(stage.GetPrimAtPath("/Water"))
    stage.GetRootLayer().Save()
    stage = None
    element_path = os.path.join(fixture_dir, "budget_sea_element.usda")
    stage = Usd.Stage.CreateNew(element_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/Ocean")
    UsdGeom.Scope.Define(stage, "/Ocean/geometry")
    UsdGeom.Xform.Define(stage, "/Ocean/geometry/water").GetPrim().GetPayloads().AddPayload("./budget_sea_water.usda")
    stage.SetDefaultPrim(stage.GetPrimAtPath("/Ocean"))
    stage.GetRootLayer().Save()
    stage = None
    sea_scene_path = os.path.join(fixture_dir, "budget_sea_scene.usda")
    stage = Usd.Stage.CreateNew(sea_scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    UsdGeom.Xform.Define(stage, "/World/Sea")
    for k, path in enumerate(SEA_ELEMENTS):
        element = UsdGeom.Xform.Define(stage, path)
        element.AddTranslateOp().Set(Gf.Vec3d(3.0 * k, 0.0, 0.0))
        element.GetPrim().GetPayloads().AddPayload("./budget_sea_element.usda")
        element.GetPrim().SetInstanceable(True)
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.setPosition(0, 0)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)
    for name in ("polygonBudget", "polygonLimit", "loadBudget", "loadLimit", "countWholeScene", "cullDistance",
                 "fractionDistance", "fractionPercent", "budgetBoxes"):
        require(viewer.getParam(name) is not None, "the Viewer has a %s knob" % name)
    check(viewer.getParam("polygonBudget").getValue() is True and viewer.getParam("polygonBudget").getDefaultValue() is True,
          "Polygon Budget is on by default")
    preferences = NatronEngine.natron.getSettings()
    check(preferences.getParam("viewer3DPolygonBudget").getDefaultValue() is True
          and preferences.getParam("viewer3DLoadBudget").getDefaultValue() is False,
          "the preferences start new Viewers with Polygon Budget on and Load Budget off")
    check(viewer.getParam("loadBudget").getValue() is False and viewer.getParam("loadBudget").getDefaultValue() is False,
          "Load Budget is off by default")
    check(viewer.getParam("loadLimit").getValue() == DEFAULT_LOAD_LIMIT
          and viewer.getParam("loadLimit").getDefaultValue() == DEFAULT_LOAD_LIMIT,
          "Load Limit defaults to %d (%r)" % (DEFAULT_LOAD_LIMIT, viewer.getParam("loadLimit").getValue()))

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        v = views[0]
        if not v.property("natronSceneRecordBudget") or not v.property("natronSceneRecordBoxes"):
            v.setProperty("natronSceneRecordBudget", True)
            v.setProperty("natronSceneRecordBoxes", True)
            v.update()
        return v

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def budget():
        v = view()
        value = v.property("natronSceneBudget") if v is not None else None
        return dict(value) if value else {}

    def hud():
        v = view()
        return str(v.property("natronSceneBudgetHud") or "") if v is not None else ""

    def budget_boxes():
        """The budget boxes the last frame drew: [path, kind, x, y] each."""
        v = view()
        boxes = v.property("natronSceneBoxes") if v is not None else None
        return [(str(b[0]), str(b[1]), float(b[3]), float(b[4])) for b in (boxes or []) if str(b[1]).startswith("budgetBox")]

    def tallest_budget_box(kind):
        """The budget box of kind drawn tallest on screen, as (path, x, y, height), or None. Each unit is
        a flat tile, and a far one seen at this camera's low angle is under a pixel tall: no pixel's ray
        reliably meets it, so the clicks go to the nearest."""
        v = view()
        boxes = v.property("natronSceneBoxes") if v is not None else None
        found = [(str(b[0]), float(b[3]), float(b[4]), float(b[8]) - float(b[6])) for b in (boxes or []) if str(b[1]) == kind]
        return max(found, key=lambda b: b[3]) if found else None

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def distance(path, eye):
        c = CENTRES[path]
        return math.sqrt(sum((c[a] - eye[a]) ** 2 for a in range(3)))

    def eye():
        e = budget().get("eye") or [0.0, 0.0, 0.0]
        return [float(x) for x in e]

    def paths(key):
        return sorted(str(p) for p in (budget().get(key) or []))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def solved():
        b = budget()
        # A recount of the units bumps the engine's serial without a new request, so an applied budget
        # answers the latest request when its serial is at least the requested one.
        return (int(b.get("serial", 0)) > 0 and int(b.get("serial", 0)) >= int(b.get("requested", 0))
                and not b.get("idlePending", False))

    def resolve(label, edit):
        """Runs edit, then waits for the budget it brings to reach the screen."""
        before = int(budget().get("requested", 0))
        edit()
        ok = yield ("until", lambda: int(budget().get("requested", 0)) > before and solved(), POLL_TIMEOUT_S)
        check(ok, "%s: a new budget is solved and applied (%r)" % (label, dict((k, budget().get(k)) for k in
                                                                              ("serial", "requested", "idlePending"))))
        yield settle()

    def set_knob(name, value):
        return lambda: viewer.getParam(name).setValue(value)

    def wheel(v, notches=1):
        centre = QPointF(v.rect().center())
        event = QWheelEvent(centre, QPointF(v.mapToGlobal(v.rect().center())), QPoint(0, 0), QPoint(0, 120 * notches),
                            Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False)
        QApplication.sendEvent(v, event)
        QApplication.processEvents()

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              Qt.NoModifier))

    def click(v, pos):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def frame_all():
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()

    def open_menu(on_menu):
        """menu.exec() runs a nested event loop, so on_menu is scheduled before it and runs inside it,
        fetching the menu fresh; it must close the menu itself."""
        state = {}

        def fire():
            try:
                on_menu()
            except Exception:
                check(False, "menu handler error: " + traceback.format_exc())
                close_menus()

        def go():
            v = view()
            centre = v.rect().center()
            QTimer.singleShot(500, fire)
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre),
                                                        Qt.NoModifier))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def open_budget_submenu():
        """Opens the Polygon Budget submenu from the open context menu with a Right key press and
        returns it as the active popup. A wrapper from findChild() or menu() is marked deleted once
        the wrapper it came from is collected, so only the static activePopupWidget() is used."""
        top = QApplication.activePopupWidget()
        if top is None:
            return None
        entry = next((a for a in top.actions() if a.text().replace("&", "") == "Polygon Budget"), None)
        if entry is None:
            return None
        top.setActiveAction(entry)
        QApplication.processEvents()
        QTest.keyClick(top, Qt.Key_Right)
        QApplication.processEvents()
        sub = QApplication.activePopupWidget()
        return sub if sub is not None and sub.objectName() == "polygonBudgetMenu" else None

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = menu_of(act)
                    if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().replace("&", "").lower().startswith(prefix):
                                return a
        return None

    def screen_grab():
        v = view()
        if v is None:
            return QImage()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height()).convertToFormat(QImage.Format_RGBX8888)

    def flat(image):
        data = bytes(image.constBits())[:image.sizeInBytes()]
        return data == data[:4] * (len(data) // 4)

    def paints_held():
        v = view()
        return bool(v.property("natronScenePaintsHeld")) if v is not None else False

    def grab():
        """The view's area of the screen once the view's paints are no longer held. Held paints keep
        the last frame on screen; a flat area once they are released is a frame the window never
        showed, which nothing the script does to the window should be needed to bring back."""
        ok = yield ("until", lambda: not paints_held(), POLL_TIMEOUT_S)
        check(ok, "the view's paints are released")
        image = screen_grab()
        tries = 0
        while (image.isNull() or flat(image)) and tries < 4:
            yield ("sleep", SETTLE_MS)
            image = screen_grab()
            tries += 1
        check(not image.isNull() and not flat(image),
              "the view is on screen (%d grabs after the first, paints held: %r)" % (tries, paints_held()))
        return image

    def save(name):
        yield from grab()
        shot(name + ".png")

    def check_farthest_first(label):
        e = eye()
        demoted = paths("demotedPaths")
        kept = [p for p in CENTRES if p not in demoted and p not in paths("culledPaths")]
        if not check(len(demoted) > 0 and len(kept) > 0, "%s: some units are demoted and some kept (%d, %d)" %
                     (label, len(demoted), len(kept))):
            return
        nearest_demoted = min(distance(p, e) for p in demoted)
        farthest_kept = max(distance(p, e) for p in kept)
        check((nearest_demoted + 2 * UNIT_RADIUS) * (1.0 + BUDGET_BAND) / (1.0 - BUDGET_BAND) >= farthest_kept,
              "%s: no kept unit is farther than a demoted one beyond the band (nearest demoted %.2f, farthest kept %.2f)" %
              (label, nearest_demoted, farthest_kept))

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        frame_all()
        ok = yield ("until", solved, POLL_TIMEOUT_S)
        if not ok:
            b = budget()
            # solved: the worker's latest budget, applied or not; countsDiscarded: unit counts dropped as stale.
            report("NOTE budget worker: requested %r, solved %r, applied %r, counts discarded %r, camera serial %r" %
                   (b.get("requested"), b.get("solved"), b.get("serial"), b.get("countsDiscarded"), b.get("cameraSerial")))
        require(ok, "the default budget is solved once the camera rests (%r)" % (budget(),))

        section("default limit")
        b = budget()
        check(b.get("on") is True, "the budget is on by default")
        check(b.get("bound") is True, "Storm's filter takes the budget")
        check(int(b.get("limit", 0)) == DEFAULT_LIMIT, "the limit is the default %d (%r)" % (DEFAULT_LIMIT, b.get("limit")))
        check(int(b.get("demoted", -1)) == 0 and int(b.get("culled", -1)) == 0,
              "nothing is demoted or culled under the default limit (%r, %r)" % (b.get("demoted"), b.get("culled")))
        check(budget_boxes() == [], "no budget box is drawn (%r)" % budget_boxes()[:3])
        yield from save("scene-budget-none")

        section("limit")
        limit = TOTAL_FACES // 2
        yield from resolve("Polygon Limit %d" % limit, set_knob("polygonLimit", limit))
        b = budget()
        check(int(b.get("drawn", TOTAL_FACES)) <= limit, "at most the limit is drawn (%r)" % b.get("drawn"))
        check(int(b.get("demoted", 0)) == len(paths("demotedPaths")), "the demoted count matches the demoted units")
        check(int(b.get("hidden", 0)) + int(b.get("masked", 0)) > 0, "the filter hides the demoted units (%r, %r)" %
              (b.get("hidden"), b.get("masked")))
        check_farthest_first("Polygon Limit %d" % limit)
        drawn_paths = set(p for p, _, _, _ in budget_boxes())
        demoted = paths("demotedPaths")
        check(all((p in drawn_paths) or p.startswith(INSTANCER + "[") for p in demoted),
              "every demoted mesh draws a budget box (%r missing)" % [p for p in demoted if p not in drawn_paths][:3])

        section("hud")
        b = budget()
        expected = "Budget: %d / %d polys, %d demoted, %d culled" % (int(b["drawn"]), int(b["limit"]), int(b["demoted"]),
                                                                    int(b["culled"]))
        check(hud() == expected, "the HUD line reads %r (%r)" % (expected, hud()))
        yield from resolve("Polygon Limit 100", set_knob("polygonLimit", 100))
        check("alone exceeds the limit" in hud(), "the HUD names a unit that alone exceeds the limit (%r)" % hud())
        alone = str(budget().get("aloneOverLimit", ""))
        check(alone != "" and alone in hud(), "the HUD names %r (%r)" % (alone, hud()))

        section("picking")
        boxes = budget_boxes()
        if check(len(boxes) > 0, "budget boxes are drawn with every unit over the limit"):
            budget_box_paths = set(p for p, _, _, _ in boxes)
            pickable = set(p for p in budget_box_paths if not p.startswith(INSTANCER + "["))
            pickable.add(PROTOTYPE)
            target = tallest_budget_box("budgetBox")
            if check(target is not None, "a mesh budget box is drawn"):
                click(view(), QPoint(int(round(target[1])), int(round(target[2]))))
                yield settle()
                picked = selection()
                check(len(picked) == 1 and picked[0] in pickable,
                      "a click on %s's budget box, %.1f px tall, selects a budget box's prim (%r)" % (target[0], target[3], picked))
            target = tallest_budget_box("budgetBoxInstance")
            if check(target is not None, "an instance budget box is drawn"):
                QMetaObject.invokeMethod(view(), "selectPaths", Q_ARG("QStringList", []))
                click(view(), QPoint(int(round(target[1])), int(round(target[2]))))
                yield settle()
                picked = selection()
                check(len(picked) == 1 and picked[0] in pickable,
                      "a click on %s's budget box, %.1f px tall, selects a budget box's prim (%r)" % (target[0], target[3], picked))
            QMetaObject.invokeMethod(view(), "selectPaths", Q_ARG("QStringList", []))

        section("explicit full row")
        yield from resolve("Polygon Limit %d" % limit, set_knob("polygonLimit", limit))
        e = eye()
        farthest = max((p for p in CENTRES if not p.startswith(INSTANCER + "[")), key=lambda p: distance(p, e))
        require(QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", farthest), Q_ARG("QString", "geometry")),
                "set %s to Full" % farthest)
        yield from resolve("Full on %s" % farthest, lambda: viewer.getParam("polygonLimit").setValue(limit - 1))
        check(farthest in paths("demotedPaths"), "%s, set to Full, is still demoted (%r)" % (farthest, paths("demotedPaths")[:5]))
        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", farthest))

        section("draw states")
        # The Scene Graph's Draw column writes through these slots.
        yield from resolve("Polygon Limit %d" % limit, set_knob("polygonLimit", limit))

        def redrawn(label, edit):
            """Runs a draw state edit, then waits for the budget the recount brings to reach the screen."""
            before = int(budget().get("serial", 0))
            edit()
            ok = yield ("until", lambda: int(budget().get("serial", 0)) > before and solved(), POLL_TIMEOUT_S)
            check(ok, "%s: the budget is solved again and applied (%r)" % (label, budget().get("serial")))
            yield settle()

        def boxed_paths():
            return set(p for p, _, _, _ in budget_boxes())

        def consistent(label):
            """Every demoted mesh draws a tinted budget box, and no box stands for anything not demoted."""
            demoted = set(paths("demotedPaths"))
            meshes = set(p for p in boxed_paths() if not p.startswith(INSTANCER + "["))
            check(meshes == set(p for p in demoted if not p.startswith(INSTANCER + "[")),
                  "%s: the mesh budget boxes are the demoted meshes (%r boxed, %r demoted)" %
                  (label, sorted(meshes)[:3], sorted(demoted)[:3]))

        e = eye()
        demoted_meshes = [p for p in paths("demotedPaths") if not p.startswith(INSTANCER + "[")]
        if check(len(demoted_meshes) > 0, "a mesh is demoted at Polygon Limit %d" % limit):
            target = max(demoted_meshes, key=lambda p: distance(p, e))
            counted = int(budget().get("counted", 0))
            yield from redrawn("Hidden on %s" % target,
                               lambda: QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", target), Q_ARG("QString", "hide")))
            check(target not in paths("demotedPaths") and target not in paths("culledPaths"),
                  "a Hidden %s is never demoted or culled" % target)
            check(target not in boxed_paths(), "a Hidden %s draws no budget box" % target)
            check(int(budget().get("counted", 0)) == counted - MESH_FACES, "a Hidden %s counts no faces (%r, was %r)" %
                  (target, budget().get("counted"), counted))
            consistent("Hidden on %s" % target)

            yield from redrawn("Full on %s" % target,
                               lambda: QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", target), Q_ARG("QString", "geometry")))
            check(int(budget().get("counted", 0)) == counted, "a Full %s counts again (%r, was %r)" %
                  (target, budget().get("counted"), counted))
            check(int(budget().get("drawn", TOTAL_FACES)) <= limit, "at most the limit is drawn (%r)" % budget().get("drawn"))
            consistent("Full on %s" % target)

            # The USDRead draws /World in full and the scene has no payload, so Load All changes no unit
            # and needs no new solve; the budget on screen must still answer the latest request.
            QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", "/World"), Q_ARG("QString", "geometryLoad"))
            yield settle()
            ok = yield ("until", solved, POLL_TIMEOUT_S)
            check(ok, "Load All on /World: the applied budget answers the latest request (%r)" % budget().get("serial"))
            yield settle()
            check(int(budget().get("counted", 0)) == counted, "Load All counts what Full did (%r, was %r)" %
                  (budget().get("counted"), counted))
            consistent("Load All on /World")

            yield from redrawn("Hidden on %s" % INSTANCER,
                               lambda: QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", INSTANCER), Q_ARG("QString", "hide")))
            check(not any(p.startswith(INSTANCER + "[") for p in paths("demotedPaths")), "a Hidden instancer's instances are never demoted")
            check(not any(p.startswith(INSTANCER + "[") for p in boxed_paths()), "a Hidden instancer's instances draw no budget box")
            consistent("Hidden on %s" % INSTANCER)

            yield from resolve("Polygon Limit %d" % TOTAL_FACES, set_knob("polygonLimit", TOTAL_FACES))
            check(int(budget().get("demoted", -1)) == 0 and budget_boxes() == [],
                  "under the limit nothing stays demoted and no budget box is drawn (%r, %r)" %
                  (budget().get("demoted"), budget_boxes()[:3]))
            for path in (target, INSTANCER, "/World"):
                QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", path))
            yield from resolve("Polygon Limit %d" % limit, set_knob("polygonLimit", limit))

        section("budget boxes")
        # The draw states section leaves Polygon Limit at limit, so each look also moves it off limit to
        # bring a new solve.
        for label, value in BUDGET_BOXES:
            yield from resolve("Budget Boxes %s" % label, lambda value=value: (
                viewer.getParam("budgetBoxes").setValue(value), viewer.getParam("polygonLimit").setValue(limit + 1 + value)))
            b = budget()
            boxes_drawn, instances, markers = (int(b.get("budgetBoxCount", 0)), int(b.get("budgetBoxInstances", 0)),
                                               int(b.get("budgetBoxMarkers", 0)))
            if label == "off":
                check(boxes_drawn == 0 and instances == 0 and markers == 0, "Off draws no budget box (%r, %r, %r)" %
                      (boxes_drawn, instances, markers))
            elif label == "marker":
                check(boxes_drawn + instances > 0 and markers == boxes_drawn + instances,
                      "Marker draws every budget box as a marker (%r, %r, %r)" % (boxes_drawn, instances, markers))
            else:
                check(boxes_drawn + instances > 0 and markers == 0, "%s draws boxes and no marker (%r, %r, %r)" %
                      (label, boxes_drawn, instances, markers))
            yield from save("scene-budget-boxes-" + label)
        viewer.getParam("budgetBoxes").setValue(0)

        section("count whole scene")
        # Each notch closes 15% of the distance; the framed scene sits well inside the view until the
        # camera is near its middle, so dolly in far enough that part of it leaves the frustum.
        for _ in range(20):
            wheel(view())
        yield from resolve("Count Whole Scene off", set_knob("polygonLimit", DEFAULT_LIMIT))
        in_view = int(budget().get("counted", 0))
        yield from resolve("Count Whole Scene on", set_knob("countWholeScene", True))
        whole = int(budget().get("counted", 0))
        check(whole == TOTAL_FACES, "Count Whole Scene counts all %d faces (%d)" % (TOTAL_FACES, whole))
        check(in_view < whole, "without it only the faces in view count (%d < %d)" % (in_view, whole))
        yield from resolve("Count Whole Scene off again", set_knob("countWholeScene", False))
        check(int(budget().get("demoted", 0)) == 0,
              "with faces to spare, nothing out of view is boxed (%r demoted)" % budget().get("demoted"))

        section("out of view")
        # The limit is what the view holds, so whatever lies out of it has no faces left over.
        yield from resolve("Polygon Limit %d, the faces in view" % in_view, set_knob("polygonLimit", in_view))
        out_of_view = paths("demotedPaths")
        check(len(out_of_view) > 0 and int(budget().get("drawn", 0)) <= in_view,
              "the units out of view are budget boxes (%d demoted, %r drawn of %d)" %
              (len(out_of_view), budget().get("drawn"), in_view))
        check(int(budget().get("counted", 0)) <= in_view,
              "only the faces in view count against the limit (%r)" % budget().get("counted"))
        held = int(budget().get("serial", 0))
        frame_all()
        yield ("sleep", 50)
        check(int(budget().get("serial", 0)) == held and paths("demotedPaths") == out_of_view,
              "framing keeps the out-of-view units boxed until the camera rests (%r -> %r)" %
              (held, budget().get("serial")))
        ok = yield ("until", lambda: int(budget().get("serial", 0)) > held and solved(), POLL_TIMEOUT_S)
        check(ok, "the framed camera's budget is solved")
        yield settle()
        framed_demoted = paths("demotedPaths")
        check(len(set(out_of_view) - set(framed_demoted)) > 0,
              "units that came into view are drawn once the camera rests (%d of %d still boxed)" %
              (len(set(out_of_view) & set(framed_demoted)), len(out_of_view)))
        check_farthest_first("Polygon Limit %d, framed" % in_view)
        yield from resolve("Polygon Limit back to the default", set_knob("polygonLimit", DEFAULT_LIMIT))

        section("cull distance")
        e = eye()
        ordered = sorted(distance(p, e) for p in CENTRES)
        cull = ordered[len(ordered) // 2]
        yield from resolve("Cull Distance %.2f" % cull, set_knob("cullDistance", cull))
        e = eye()
        culled = paths("culledPaths")
        check(len(culled) > 0 and int(budget().get("culled", 0)) == len(culled),
              "units beyond %.2f are culled (%d, count %r)" % (cull, len(culled), budget().get("culled")))
        check(all(distance(p, e) + UNIT_RADIUS >= cull for p in culled), "no culled unit is nearer than the distance")
        check(all(distance(p, e) - UNIT_RADIUS <= cull for p in CENTRES if p not in culled),
              "every unit well beyond the distance is culled")
        drawn_paths = set(p for p, _, _, _ in budget_boxes())
        check(not any(p in drawn_paths for p in culled), "no budget box is drawn for a culled unit")
        yield from resolve("Cull Distance off", set_knob("cullDistance", 0.0))

        section("fraction")
        yield from resolve("Fraction Distance 0.001", set_knob("fractionDistance", 0.001))
        first = paths("fractionedPaths")
        expected_kept = INSTANCES * 25 // 100
        check(abs((INSTANCES - len(first)) - expected_kept) <= INSTANCES // 10,
              "Fraction Percent 25 keeps about %d of %d instances (%d)" % (expected_kept, INSTANCES, INSTANCES - len(first)))
        check(int(budget().get("facedMeshes", 0)) > 0, "the meshes beyond the distance drop faces (%r)" %
              budget().get("facedMeshes"))
        before = eye()

        def move_back():
            for _ in range(3):
                wheel(view(), -1)

        yield from resolve("Fraction from a second camera", move_back)
        second = paths("fractionedPaths")
        check(eye() != before, "the second camera is another one (%r, %r)" % (before, eye()))
        check(first == second, "the fractioned instances are the same from both cameras (%d vs %d, %r)" %
              (len(first), len(second), sorted(set(first) ^ set(second))[:5]))
        yield from resolve("Fraction Distance off", set_knob("fractionDistance", 0.0))

        section("camera moves")
        yield from resolve("Polygon Limit %d" % limit, set_knob("polygonLimit", limit))

        def move(seen):
            # Alternating in and out keeps the camera clear of the scene over a long move.
            for i in range(MOVE_STEPS):
                wheel(view(), 1 if i % 2 == 0 else -1)
                yield ("sleep", MOVE_STEP_MS)
                b = budget()
                seen.append((int(b.get("serial", 0)), int(b.get("requested", 0)), int(b.get("cameraSerial", 0))))

        # The viewer carries its average gap between camera frames from one move to the next, so a
        # move at this cadence first sets the idle interval the measured move is judged against.
        before = int(budget().get("requested", 0))
        yield from move([])
        ok = yield ("until", lambda: int(budget().get("requested", 0)) > before and solved(), POLL_TIMEOUT_S)
        check(ok, "a warm-up move is solved once the camera rests (%r)" %
              dict((k, budget().get(k)) for k in ("serial", "requested", "idlePending")))
        yield settle()

        refused = int(budget().get("solvesRefused", 0))
        held = int(budget().get("serial", 0))
        requested = int(budget().get("requested", 0))
        camera = int(budget().get("cameraSerial", 0))
        seen = []
        started = time.monotonic()
        yield from move(seen)
        moved_ms = 1000.0 * (time.monotonic() - started)
        frames = len(set(c for _, _, c in seen if c != camera))
        check(moved_ms > IDLE_MAX_MS and frames >= 4,
              "the move outlasts the longest idle interval and is drawn frame by frame (%.0f ms, %d camera frames)" %
              (moved_ms, frames))
        check(all(s == held for s, _, _ in seen), "the applied budget holds while the camera moves (%d -> %r)" %
              (held, [s for s, _, _ in seen]))
        check(all(r == requested for _, r, _ in seen), "no budget is requested while the camera moves (%d -> %r)" %
              (requested, [r for _, r, _ in seen]))
        check(budget().get("idlePending") is True, "a solve waits for the camera to rest")
        ok = yield ("until", lambda: int(budget().get("serial", 0)) > held and solved(), POLL_TIMEOUT_S)
        check(ok, "a new budget is applied once the camera rests (%r -> %r)" % (held, budget().get("serial")))
        ok = yield ("until", lambda: float(budget().get("firstFrameMs", -1.0)) >= 0.0, POLL_TIMEOUT_S)
        b = budget()
        latency = dict((k, b.get(k)) for k in ("stopToSolveMs", "requestToSolveMs", "solveToApplyMs", "applyMs",
                                               "firstFrameMs", "stopToFrameMs", "stopToFrameFrames"))
        report("NOTE budget after a stop: %r, %r solves discarded" % (latency, b.get("solvesDiscarded")))
        check(ok and 0 < int(b.get("stopToFrameFrames", 0)) <= STOP_FRAMES,
              "the budget is drawn within %d frames of the camera's stop (%r)" % (STOP_FRAMES, latency))
        check(float(b.get("stopToSolveMs", -1.0)) >= 0.0 and float(b.get("stopToFrameMs", -1.0)) >= float(b.get("stopToSolveMs", -1.0)),
              "the time from the stop to the solve and to its first frame is known (%r)" % latency)
        check(int(b.get("solvesRefused", 0)) == refused,
              "no budget solved after the stop is refused (%d -> %r)" % (refused, b.get("solvesRefused")))

        section("menu")

        def edit_in_menu():
            menu = open_budget_submenu()
            if not check(menu is not None, "the context menu has a Polygon Budget submenu"):
                close_menus()
                return
            names = set(a.objectName() for a in menu.actions())
            check({"polygonBudget", "countWholeScene", "loadBudget"} <= names, "the submenu has the toggles (%r)" %
                  sorted(names))
            load_box = menu.findChild(QDoubleSpinBox, "loadLimit")
            check(load_box is not None and load_box.value() == viewer.getParam("loadLimit").getValue(),
                  "the submenu's Load Limit shows the knob (%r)" % (load_box.value() if load_box is not None else None))
            box = menu.findChild(QDoubleSpinBox, "polygonLimit")
            if check(box is not None and box.value() == limit, "the submenu's Polygon Limit shows the knob (%r)" %
                     (box.value() if box is not None else None)):
                shot("scene-budget-menu.png")
                # The spin box passes Return on to the menu, which triggers its active action: make
                # that the box's row, as hovering it does, not the Polygon Budget toggle the Right key highlighted.
                row = box.parentWidget()
                menu.setActiveAction(next((a for a in menu.actions()
                                           if isinstance(a, QWidgetAction) and a.defaultWidget() == row), None))
                QApplication.processEvents()
                box.setFocus()
                box.selectAll()
                QTest.keyClicks(box, "1234")
                QTest.keyClick(box, Qt.Key_Return)
                QApplication.processEvents()
            close_menus()

        state = open_menu(edit_in_menu)
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        yield settle()
        check(viewer.getParam("polygonLimit").getValue() == 1234, "the menu edit sets the knob (%r)" %
              viewer.getParam("polygonLimit").getValue())
        check(viewer.getParam("polygonBudget").getValue(), "the menu edit leaves the budget on")
        undo = edit_menu_action("undo")
        if check(undo is not None and undo.isEnabled(), "Edit > Undo is enabled after the menu edit"):
            undo.trigger()
            QApplication.processEvents()
            yield settle()
            check(viewer.getParam("polygonLimit").getValue() == limit, "Undo puts the limit back (%r)" %
                  viewer.getParam("polygonLimit").getValue())

        section("budget off")
        viewer.getParam("polygonBudget").setValue(False)
        ok = yield ("until", lambda: int(budget().get("serial", -1)) == 0 and budget().get("on") is False, POLL_TIMEOUT_S)
        check(ok, "turning the budget off clears the applied budget (%r)" % budget().get("serial"))
        yield settle()
        b = budget()
        check(int(b.get("hidden", -1)) == 0 and int(b.get("masked", -1)) == 0 and int(b.get("facedMeshes", -1)) == 0,
              "the filter hides nothing (%r, %r, %r)" % (b.get("hidden"), b.get("masked"), b.get("facedMeshes")))
        check(budget_boxes() == [], "no budget box is drawn (%r)" % budget_boxes()[:3])
        check(hud() == "", "the HUD line is hidden (%r)" % hud())
        yield from save("scene-budget-off")

        section("rows inside a native instance")

        def draw_stats():
            v = view()
            stats = v.property("natronSceneDrawStats") if v is not None else None
            return dict(stats) if stats else {}

        def presented():
            v = view()
            return int(v.property("natronSceneDrawPresented") or 0) if v is not None else 0

        def changed_pixels(first, second):
            if first.isNull() or first.size() != second.size():
                return None
            a = bytes(first.constBits())[:first.sizeInBytes()]
            b = bytes(second.constBits())[:second.sizeInBytes()]
            if a == b:
                return 0
            return sum(1 for i in range(0, len(a), 4) if a[i:i + 3] != b[i:i + 3])

        def draw_edit(label, method, *args):
            """Calls a draw-state slot and waits until the frame that shows it is presented."""
            before = int(draw_stats().get("posted", 0))
            require(QMetaObject.invokeMethod(view(), method, *args), "%s: the scene view has %s" % (label, method))
            posted = int(draw_stats().get("posted", 0))
            if not check(posted > before, "%s: the draw state changed something" % label):
                return
            ok = yield ("until", lambda: presented() >= posted, POLL_TIMEOUT_S)
            check(ok, "%s: reached the screen" % label)
            yield ("sleep", 2 * SETTLE_MS)

        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        prune = app.createNode("USDPrune", -1, None, props)
        require(prune is not None, "create USDPrune", plugin_problem("USDPrune"))
        prune.setPosition(0, 100)
        prune.getParam("primPattern").setValue("/World/Elsewhere")
        require(prune.connectInput(0, usd), "connect the USDPrune to the USDRead")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, prune), "connect the Viewer to the USDPrune")
        usd.getParam("filename").setValue(instance_scene_path)
        yield settle()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows %s" % instance_scene_path)
        yield from draw_edit("Load All on /World/Island", "setDrawState", Q_ARG("QString", "/World/Island"),
                             Q_ARG("QString", "geometryLoad"))
        ok = yield ("until", lambda: scene_drawn() and int(view().property("natronSceneLoadsPending") or 0) == 0,
                    POLL_TIMEOUT_S)
        check(ok, "Load All on /World/Island loads the mountain's payload")
        frame_all()
        yield ("sleep", 2 * SETTLE_MS)
        yield from save("scene-budget-instance-shown")
        base = yield from grab()
        changes = {}
        for part in MOUNTAIN_PARTS:
            yield from draw_edit("Hidden on %s" % part, "setDrawState", Q_ARG("QString", part), Q_ARG("QString", "hide"))
            changes[part] = changed_pixels(base, (yield from grab()))
            check(bool(changes[part]), "Hidden on %s changes the image (%r)" % (part, changes[part]))
            check(int(draw_stats().get("maskedInstances", -1)) == 0,
                  "Hidden on %s masks no instance (%r)" % (part, draw_stats().get("maskedInstances")))
            if part.endswith("xgPalms"):
                yield from save("scene-budget-instance-xg-hidden")
            yield from draw_edit("Full on %s" % part, "setDrawState", Q_ARG("QString", part), Q_ARG("QString", "geometry"))
            restored = changed_pixels(base, (yield from grab()))
            check(restored == 0, "Full on %s gives back the first image (%r pixels differ)" % (part, restored))
            QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", part))
            yield settle()
        report("NOTE pixels each hidden part changed: %r" % changes)
        for part in MOUNTAIN_PARTS:
            yield from draw_edit("Hidden on %s" % part, "setDrawState", Q_ARG("QString", part), Q_ARG("QString", "hide"))
        everything = changed_pixels(base, (yield from grab()))
        check(everything is not None and everything > max(v or 0 for v in changes.values()),
              "Hidden on every part hides more than any one part (%r)" % (everything,))
        for part in MOUNTAIN_PARTS:
            yield from draw_edit("clear %s" % part, "clearDrawState", Q_ARG("QString", part))
        restored = changed_pixels(base, (yield from grab()))
        check(restored == 0, "clearing the parts gives back the first image (%r pixels differ)" % (restored,))

        section("loading stops at the load limit")

        def loads_held():
            v = view()
            return str(v.property("natronSceneLoadsHeld") or "") if v is not None else ""

        def loaded_faces():
            v = view()
            return int(v.property("natronSceneLoadedFaces") or 0) if v is not None else 0

        def loads_pending():
            v = view()
            return bool(v.property("natronSceneLoadsPending")) if v is not None else True

        def held_hud():
            return str(view().property("natronSceneLoadsHeldHud") or "")

        def show_town():
            usd.getParam("filename").setValue(town_scene_path)
            yield settle()
            ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
            require(ok, "the scene view shows %s" % town_scene_path)

        def load_town():
            QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", "/World/Town"), Q_ARG("QString", "geometryLoad"))

        all_faces = TOWN_HOUSES * HOUSE_FACES
        prune.getParam("primPattern").setValue("/World/Nothing")

        # A low Polygon Limit only draws less: with Load Budget off, Load All loads everything.
        viewer.getParam("polygonBudget").setValue(True)
        viewer.getParam("polygonLimit").setValue(HOUSE_FACES)
        viewer.getParam("loadBudget").setValue(False)
        yield from show_town()
        skipped_before = int(view().property("natronSceneLoadFramesSkipped") or 0)
        load_town()
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == all_faces, POLL_TIMEOUT_S)
        yield ("sleep", 2 * SETTLE_MS)
        check(int(view().property("natronSceneLoadFramesSkipped") or 0) > skipped_before,
              "frames that took in a load chunk are left out of the stand-in cost")
        check(ok and loads_held() == "", "with Load Budget off, Load All loads the whole town past the Polygon "
              "Limit (%d of %d faces, %r)" % (loaded_faces(), all_faces, loads_held()))
        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", "/World/Town"))
        QMetaObject.invokeMethod(view(), "requestUnload", Q_ARG("QStringList", ["/World/Town"]))
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == 0, POLL_TIMEOUT_S)
        check(ok, "unloading the town gives back its faces (%d)" % loaded_faces())

        viewer.getParam("polygonLimit").setValue(DEFAULT_LIMIT)
        viewer.getParam("loadBudget").setValue(True)
        viewer.getParam("loadLimit").setValue(HOUSE_FACES)
        yield settle()
        load_town()
        ok = yield ("until", lambda: loads_held() == "budget" and not loads_pending(), POLL_TIMEOUT_S)
        check(ok, "Load All past the Load Limit stops (%r)" % loads_held())
        faces = loaded_faces()
        check(HOUSE_FACES <= faces < all_faces,
              "loading stopped with part of the town loaded (%d of %d faces)" % (faces, all_faces))
        yield ("sleep", 2 * SETTLE_MS)
        held_line = held_hud()
        check(held_line.startswith("Load limit reached") and "load again to override" in held_line and str(faces) in held_line,
              "the HUD says the load limit is reached and how to override it (%r)" % held_line)
        yield from save("scene-budget-loading-stopped")
        yield ("sleep", 2 * SETTLE_MS)
        check(loaded_faces() == faces and loads_held() == "budget", "held loads stay held (%d faces)" % loaded_faces())

        # The same load again goes past the limit.
        load_town()
        ok = yield ("until", lambda: loads_held() == "" and not loads_pending()
                    and loaded_faces() == all_faces, POLL_TIMEOUT_S)
        check(ok, "Load All again loads the rest past the Load Limit (%d of %d faces, %r)" %
              (loaded_faces(), all_faces, loads_held()))
        yield ("sleep", 2 * SETTLE_MS)
        check(held_hud() == "", "the HUD no longer says the limit is reached (%r)" % held_hud())

        # The override lasts for that request only: once unloaded, a new Load All stops again.
        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", "/World/Town"))
        QMetaObject.invokeMethod(view(), "requestUnload", Q_ARG("QStringList", ["/World/Town"]))
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == 0, POLL_TIMEOUT_S)
        check(ok, "unloading the town gives back its faces (%d)" % loaded_faces())
        load_town()
        ok = yield ("until", lambda: loads_held() == "budget" and not loads_pending(), POLL_TIMEOUT_S)
        check(ok and loaded_faces() < all_faces, "after an unload, Load All stops at the Load Limit again "
              "(%d faces, %r)" % (loaded_faces(), loads_held()))

        viewer.getParam("loadLimit").setValue(DEFAULT_LOAD_LIMIT)
        ok = yield ("until", lambda: loads_held() == "" and not loads_pending()
                    and loaded_faces() == all_faces, POLL_TIMEOUT_S)
        check(ok, "a higher Load Limit loads the rest (%d faces, %r)" % (loaded_faces(), loads_held()))

        # Load To Component is chunked and held as Load All is, and loading again overrides it too.
        def load_town_to_component():
            QMetaObject.invokeMethod(view(), "loadRows", Q_ARG("QStringList", ["/World/Town"]), Q_ARG("QString", "component"))

        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", "/World/Town"))
        QMetaObject.invokeMethod(view(), "requestUnload", Q_ARG("QStringList", ["/World/Town"]))
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == 0, POLL_TIMEOUT_S)
        check(ok, "unloading the town gives back its faces (%d)" % loaded_faces())
        viewer.getParam("loadLimit").setValue(HOUSE_FACES)
        yield settle()
        load_town_to_component()
        ok = yield ("until", lambda: loads_held() == "budget" and not loads_pending(), POLL_TIMEOUT_S)
        faces = loaded_faces()
        check(ok and HOUSE_FACES <= faces < all_faces,
              "Load To Component past the Load Limit stops (%d of %d faces, %r)" % (faces, all_faces, loads_held()))
        yield ("sleep", 2 * SETTLE_MS)
        check(loaded_faces() == faces and loads_held() == "budget",
              "a held Load To Component stays held (%d faces)" % loaded_faces())
        load_town_to_component()
        ok = yield ("until", lambda: loads_held() == "" and not loads_pending()
                    and loaded_faces() == all_faces, POLL_TIMEOUT_S)
        check(ok, "Load To Component again loads the rest past the Load Limit (%d of %d faces, %r)" %
              (loaded_faces(), all_faces, loads_held()))
        viewer.getParam("loadLimit").setValue(DEFAULT_LOAD_LIMIT)

        viewer.getParam("loadBudget").setValue(False)

        section("a long load and a draw-state change settle")

        def churn():
            v = view()
            b = budget()
            return {"applies": int(b.get("applies", 0)), "drops": int(b.get("budgetBoxDrops", 0)),
                    "boxFrames": int(b.get("budgetBoxFrames", 0)), "held": int(b.get("held", 0)),
                    "storm": int(v.property("natronSceneStormPaints") or 0) if v is not None else 0,
                    "paints": int(v.property("natronScenePaintCount") or 0) if v is not None else 0}

        def settles(label, before):
            """After label's change: the loads end, nothing is held back, and the budget, its boxes and
            Storm's frames stop changing. A budget that went back and forth would keep them changing."""
            ok = yield ("until", lambda: not loads_pending() and solved() and churn()["held"] == 0, POLL_TIMEOUT_S)
            check(ok, "%s: the loads end and the budget holds nothing back (%r)" % (label, churn()))
            yield ("sleep", 2 * SETTLE_MS)
            rest = churn()
            yield ("sleep", 4 * SETTLE_MS)
            after = churn()
            check(after["applies"] == rest["applies"],
                  "%s: no budget is applied once settled (%d -> %d)" % (label, rest["applies"], after["applies"]))
            check(after["storm"] - rest["storm"] <= 2,
                  "%s: Storm stops rendering once settled (%d frames in %d ms)" % (label, after["storm"] - rest["storm"],
                                                                                4 * SETTLE_MS))
            check(after["drops"] - before["drops"] <= 1,
                  "%s: the budget boxes go out at most once (%d times)" % (label, after["drops"] - before["drops"]))
            report("NOTE %s: %d budgets applied, %d Storm frames, %d paints, %d frames with budget boxes, %d without "
                   "after one with" % (label, after["applies"] - before["applies"], after["storm"] - before["storm"],
                                       after["paints"] - before["paints"], after["boxFrames"] - before["boxFrames"],
                                       after["drops"] - before["drops"]))
            return after

        # The camera is left over from the town and sees only part of the city, so the whole scene is
        # counted, and the limit keeps fewer houses than the camera sees for some boxes to be in view.
        CITY_LIMIT = HOUSE_FACES * 4
        viewer.getParam("countWholeScene").setValue(True)
        viewer.getParam("polygonLimit").setValue(CITY_LIMIT)
        usd.getParam("filename").setValue(city_scene_path)
        yield settle()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows %s" % city_scene_path)
        def blank_paints():
            v = view()
            return int(v.property("natronSceneBlankPaints") or 0) if v is not None else 0

        def stale_cue():
            """The view's stale cue: (shown, the work it is behind on, the line drawn, the corner part's
            geometry in the view's parent and the view's own, or None for either before the first cue)."""
            # Nothing is held across a call or a yield, and no parent wrapper is made: one dies with
            # the C++ widget whenever the view's parent tears down.
            try:
                v = view()
                if v is None:
                    return (False, "", "", None, None)
                geometry = v.geometry()
                corner = v.property("natronSceneStaleCueRect")
                cue = None
                if corner is not None and not corner.isNull():
                    cue = corner.translated(geometry.left(), geometry.top())
                return (bool(v.property("natronStaleCueVisible")), str(v.property("natronSceneStaleWork") or ""),
                        str(v.property("natronSceneStaleCueText") or ""), cue, geometry)
            except RuntimeError:
                return (False, "", "", None, None)

        def cue_on_screen():
            """Whether the frame the view's window swapped last carries the cue's corner part: the cue
            is placed at once, but reaches the screen only with a later swap."""
            try:
                v = view()
                shown = v.property("natronSceneStaleCueShownRect") if v is not None else None
                return shown is not None and not shown.isNull()
            except RuntimeError:
                return False

        # With no delay or hold the cue follows the view's state alone.
        cue_delay = preferences.getParam("staleCueDelay")
        cue_hold = preferences.getParam("staleCueHold")
        cue_timing = (cue_delay.getValue(), cue_hold.getValue())
        cue_delay.setValue(0)
        cue_hold.setValue(0)
        # The timing is read as the view falls behind, so the load must start from a current view.
        ok = yield ("until", lambda: stale_cue()[1] == "", POLL_TIMEOUT_S)
        check(ok, "the city's view is current before its Load All (%r)" % (stale_cue()[:3],))
        cue_samples = []
        marker_shot = False

        city_faces = CITY_HOUSES * HOUSE_FACES
        faces_before = loaded_faces()
        check(faces_before < city_faces, "the city is not yet loaded before its Load All (%d of %d faces)" %
              (faces_before, city_faces))
        before = churn()
        blank_before = blank_paints()
        QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", "/World/City"), Q_ARG("QString", "geometryLoad"))
        # Sampled between load chunks: a paint that clears the view to the background while the loads
        # run is the grey flash, however soon the next frame covers it.
        flashes = []
        sampled = 0

        def city_loading():
            # natronSceneLoadsPending is only the requests the load thread has yet to take: it is
            # false while a chunk is serviced, so part of the city loaded marks the load in progress.
            return loads_pending() or faces_before < loaded_faces() < city_faces
        # What the budget holds back of each chunk is drawn as budget boxes until a budget has it. The
        # frames are counted as they are drawn: the published budget changes only at paints, which
        # stay held while the render thread works, so samples of it would miss most frames.
        held_box_frames = int(budget().get("heldBoxFrames", 0))
        held_bare_frames = int(budget().get("heldBareFrames", 0))
        # The draw-state change reaches the load thread a turn of the event loop or more after the
        # call, so the loop runs until the city is in rather than while a load is seen pending.
        while sampled < 3000:
            if blank_paints() != blank_before:
                flashes.append(sampled)
            sample = (city_loading(), int(budget().get("held", 0))) + stale_cue()
            cue_samples.append(sample)
            if sample[0] and sample[4] and sample[5] is not None and not marker_shot and cue_on_screen():
                marker_shot = True
                shot("scene-budget-stale-marker.png")
            if loaded_faces() == city_faces and not loads_pending():
                break
            yield ("sleep", 10)
            sampled += 1
        if not marker_shot:
            report("NOTE no screenshot of the stale cue: no swap showed it while the city loaded")
        after = yield from settles("Load All on the city", before)
        loading = [c for c in cue_samples if c[0]]
        current_while_loading = [c for c in loading if c[3] == ""]
        check(loading and not current_while_loading,
              "while the city loads the view reads as behind (%d of %d samples with loads pending read current)" %
              (len(current_while_loading), len(loading)))
        named = [c for c in cue_samples if c[2] and c[3] in ("loading", "budget") and c[4]]
        check(named != [], "while the city loads the stale cue is up and names the loads or the budget (%r)" %
              sorted(set((c[2], c[3], c[4]) for c in cue_samples)))
        report("NOTE stale cue while the city loads: %r" % sorted(set((c[3], c[4]) for c in cue_samples)))
        placed = [c for c in named if c[5] is not None]
        check(placed != [] and all(c[6].contains(c[5]) and c[5].top() - c[6].top() < c[6].height() // 4
                                   and c[6].right() - c[5].right() < c[6].width() // 4 for c in placed),
              "the stale cue sits inside the view at its top right (%r in %r)" %
              ((placed[0][5], placed[0][6]) if placed else (None, None)))
        ok = yield ("until", lambda: stale_cue()[:3] == (False, "", ""), POLL_TIMEOUT_S)
        check(ok, "once the city is loaded and its budget applied the stale cue goes (%r)" % (stale_cue()[:3],))
        yield from grab()
        shot("scene-budget-stale-cleared.png")
        cue_delay.setValue(cue_timing[0])
        cue_hold.setValue(cue_timing[1])
        held_box_frames = int(budget().get("heldBoxFrames", 0)) - held_box_frames
        held_bare_frames = int(budget().get("heldBareFrames", 0)) - held_bare_frames
        check(held_box_frames > 0, "houses the budget holds back while the city loads are drawn as budget boxes "
              "(%d frames with their boxes, %d without)" % (held_box_frames, held_bare_frames))
        report("NOTE frames with houses held: %d with their boxes up, %d before them" % (held_box_frames, held_bare_frames))
        check(not flashes and blank_paints() == blank_before,
              "the view keeps its last frame while the city loads (%d blank paints, first at sample %r of %d)" %
              (blank_paints() - blank_before, flashes[0] if flashes else None, sampled))
        check(loaded_faces() == CITY_HOUSES * HOUSE_FACES,
              "Load All loads the whole city (%d of %d faces)" % (loaded_faces(), CITY_HOUSES * HOUSE_FACES))
        check(int(budget().get("demoted", 0)) > 0 and int(budget().get("drawn", 0)) <= CITY_LIMIT,
              "the budget demotes part of the city (%r demoted, %r drawn)" % (budget().get("demoted"), budget().get("drawn")))
        check(after["boxFrames"] > before["boxFrames"] and budget_boxes() != [],
              "the demoted houses are drawn as budget boxes (%d boxes)" % len(budget_boxes()))
        yield from save("scene-budget-city-loaded")

        before = churn()
        frame_all()
        yield settle()
        yield from settles("framing the city", before)

        before = churn()
        QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", "/World/City/H0"), Q_ARG("QString", "hide"))
        ok = yield ("until", lambda: churn()["applies"] > before["applies"] and solved(), POLL_TIMEOUT_S)
        check(ok, "Hidden on a house solves the budget again")
        yield from settles("Hidden on a house", before)
        before = churn()
        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", "/World/City/H0"))
        ok = yield ("until", lambda: churn()["applies"] > before["applies"] and solved(), POLL_TIMEOUT_S)
        check(ok, "clearing the house solves the budget again")
        yield from settles("clearing the house", before)

        section("payloads inside native instances")

        def held_boxes():
            return int(budget().get("heldBoxCount", 0))

        # Below the faces of one element, so that the budget has something to hold back.
        viewer.getParam("polygonLimit").setValue(WATER_FACES // 2)
        usd.getParam("filename").setValue(sea_scene_path)
        yield settle()
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows %s" % sea_scene_path)
        QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", "/World/Sea"), Q_ARG("QString", "geometryLoad"))
        sea_faces = SEA_INSTANCES * WATER_FACES
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == sea_faces, POLL_TIMEOUT_S)
        check(ok, "Load All loads the water inside every instance (%d of %d faces)" % (loaded_faces(), sea_faces))
        frame_all()
        yield settle()
        ok = yield ("until", lambda: solved() and churn()["held"] == 0 and held_boxes() == 0, POLL_TIMEOUT_S)
        check(ok, "once the camera rests nothing is held back, nor drawn as a held box (%r held, %d held boxes)" %
              (churn()["held"], held_boxes()))
        # Hidden, an element's held boxes go with it whether or not a budget is solved.
        for path in SEA_ELEMENTS:
            QMetaObject.invokeMethod(view(), "setDrawState", Q_ARG("QString", path), Q_ARG("QString", "hide"))
        ok = yield ("until", lambda: held_boxes() == 0 and churn()["held"] == 0, POLL_TIMEOUT_S)
        check(ok, "Hidden on every element leaves no held box (%d held boxes, %r held)" % (held_boxes(), churn()["held"]))
        for path in SEA_ELEMENTS:
            QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", path))
        yield settle()
        QMetaObject.invokeMethod(view(), "clearDrawState", Q_ARG("QString", "/World/Sea"))
        QMetaObject.invokeMethod(view(), "requestUnload", Q_ARG("QStringList", ["/World/Sea"]))
        ok = yield ("until", lambda: not loads_pending() and loaded_faces() == 0 and held_boxes() == 0, POLL_TIMEOUT_S)
        check(ok, "unloading the sea gives back its faces and leaves no held box (%d faces, %d held boxes)" %
              (loaded_faces(), held_boxes()))

        viewer.getParam("polygonLimit").setValue(DEFAULT_LIMIT)
        viewer.getParam("countWholeScene").setValue(False)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
