"""The 3D view's Arrange commands: five picked cubes, then five picked instances, aligned Min Y and
distributed along X, each command one undo step; the Arrange menu and the Randomize popup.

Graph: USDRead of a generated scene into Viewer1. /World/c0 to /World/c4 are unit cubes at
x = -6, -4.5, 0, 1, 6 and y = 0, 1, 2, 3, 4; /World/inst is a point instancer of five unit cubes
(ids 100 to 104) at the same x and y = 8 to 12. Later a USDModifyPointInstances, its settings
open, goes between the Viewer and its input. A USDWrite probe flattens the view's input to a .usda
read back with pxr. The view is the front orthographic view (Z), framed (A).

Picks are clicks where natronSceneDrawnView puts each centre. The commands are the view's own
actions (alignMinY, distributeX), as the top bar's Arrange menu and the context menu show them;
natronSceneArrangeResult holds the last command's text and how many items it moved and missed.

Checks:
  - the top bar's Arrange button shows only once something is picked, then fits on the bar, and
    its menu shows Align, Distribute and Randomize;
  - Align Min Y puts the five cubes' bottoms on the lowest one's, keeping X; Distribute X then
    spaces their centres evenly between the end ones, -6, -3, 0, 3, 6;
  - one Undo (Ctrl+Z) takes each command back;
  - the same for five picked instances, written into the node's Recorded Edits;
  - the Randomize popup has its fields and buttons; Apply then Re-roll is still one undo step.

Writes m787-arrange-menu.png, m787-randomize.png, m787-aligned.png and m787-distributed.png to
$NATRON_GUI_TEST_OUT.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
VIEWER_NAVIGATION_PRESET = 0
LEVEL_PRIMS = 0
LEVEL_INSTANCES = 1
CUBES = ["/World/c%d" % i for i in range(5)]
INSTANCER = "/World/inst"
FIRST_ID = 100
XS = [-6.0, -4.5, 0.0, 1.0, 6.0]
DISTRIBUTED_XS = [-6.0, -3.0, 0.0, 3.0, 6.0]
CUBE_YS = [0.0, 1.0, 2.0, 3.0, 4.0]
INSTANCE_YS = [8.0, 9.0, 10.0, 11.0, 12.0]
HALF = 0.5
TOL = 1e-4

try:
    import NatronEngine
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt
    from PySide6.QtCore import QEvent, QPoint, QPointF, QRect, Qt
    from PySide6.QtGui import QAction, QGuiApplication, QKeySequence, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QAbstractButton, QApplication, QCheckBox, QDialog, QDoubleSpinBox, QMainWindow,
                                   QPushButton, QSpinBox, QToolButton, QWidget)

    from guitest import OUT, check, class_name, menu_of, plugin_problem, report, require, run, section, viewer_up, widgets_of

    SHIFT = Qt.ShiftModifier

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    level = settings.getParam("viewer3DSelectionLevel")
    require(level is not None, "Preferences have a viewer3DSelectionLevel parameter")
    original_navigation = navigation.getValue()
    original_level = level.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)
    level.setValue(LEVEL_PRIMS)

    fixture_dir = os.path.realpath(os.path.join(OUT, "m787_align_and_distribute"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "scene.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    for i, path in enumerate(CUBES):
        cube = UsdGeom.Cube.Define(stage, path)
        cube.CreateSizeAttr(1.0)
        cube.AddTranslateOp().Set(Gf.Vec3d(XS[i], CUBE_YS[i], 0.0))
        cube.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.9, 0.4 + 0.1 * i, 0.1)]))
    instancer = UsdGeom.PointInstancer.Define(stage, INSTANCER)
    proto = UsdGeom.Cube.Define(stage, INSTANCER + "/Protos/cube")
    proto.CreateSizeAttr(1.0)
    proto.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.2, 0.4, 0.9)]))
    instancer.CreatePrototypesRel().SetTargets([Sdf.Path(INSTANCER + "/Protos/cube")])
    instancer.CreateProtoIndicesAttr(Vt.IntArray([0] * 5))
    instancer.CreateIdsAttr(Vt.Int64Array([FIRST_ID + i for i in range(5)]))
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(XS[i], INSTANCE_YS[i], 0.0) for i in range(5)]))
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    viewer.setPosition(0, 300)
    probe = app.createNode("USDWrite")
    require(probe is not None, "create the probe USDWrite", plugin_problem("USDWrite"))
    probe.getParam("exportMode").setValue(2)
    probe.setPosition(300, 300)
    probe_count = [0]

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def swapped():
        return int(prop("natronSceneSwappedFrames", 0) or 0)

    def drawn_since(frames):
        """The view shows its scene in a frame swapped after the count frames was read."""
        return scene_drawn() and swapped() > frames

    def visible_bar(name):
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == name and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def tool_bar():
        return visible_bar("sceneToolBar")

    def top_bar():
        return visible_bar("sceneTopBar")

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def arrange_result():
        value = prop("natronSceneArrangeResult")
        return [str(value[0]), int(value[1]), int(value[2])] if value and len(value) == 3 else None

    def drawn_view():
        value = prop("natronSceneDrawnView")
        drawn = [float(x) for x in value] if value else []
        return drawn if len(drawn) == 19 else None

    def on_screen(world):
        """Where the drawn view puts a world point, in widget pixels; None behind the eye."""
        drawn = drawn_view()
        if drawn is None:
            return None
        m, width, height, dpr = drawn[:16], drawn[16], drawn[17], drawn[18]
        p = list(world) + [1.0]
        clip = [sum(p[r] * m[r * 4 + c] for r in range(4)) for c in range(4)]
        if clip[3] <= 0.0:
            return None
        return QPoint(int(round((clip[0] / clip[3] + 1.0) * 0.5 * width / dpr)),
                      int(round((1.0 - clip[1] / clip[3]) * 0.5 * height / dpr)))

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def deferred_clicks(v):
        return int(v.property("natronSceneDeferredClicks") or 0)

    def click(v, pos, modifiers=Qt.NoModifier):
        """Clicks pos and returns the selection once the click is picked: a click the stage could
        not pick at once waits in natronSceneDeferredClicks and selects later."""
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        if deferred_clicks(v):
            ok = yield ("until", lambda: deferred_clicks(v) == 0, POLL_TIMEOUT_S)
            require(ok, "the click at (%d, %d) is picked within %ds" % (pos.x(), pos.y(), POLL_TIMEOUT_S))
        return selection()

    def pick_all(v, centres, wanted):
        """Clicks the first centre and Shift+clicks the rest, and checks wanted is picked."""
        for i, at in enumerate(centres):
            pos = on_screen(at)
            require(pos is not None, "%r is in front of the eye" % (at,))
            yield from click(v, pos, SHIFT if i else Qt.NoModifier)
        require(selection() == sorted(wanted), "the clicks pick %r (%r)" % (sorted(wanted), selection()))

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def grab(rect):
        """The screen inside rect, a global rectangle."""
        QApplication.processEvents()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(rect.x(), rect.y(), rect.width(), rect.height())

    def global_rect(w):
        return QRect(w.mapToGlobal(QPoint(0, 0)), w.size())

    def save(image, name):
        path = os.path.join(OUT, name)
        if image is not None and not image.isNull() and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def save_view(name):
        v = view()
        save(grab(global_rect(v)) if v is not None else None, name)

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = menu_of(act)
                    if menu is not None and act.text().lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().lower().startswith(prefix):
                                return hold(a)
        return None

    def undo():
        """Ctrl+Z: the Edit menu's Undo, which owns that shortcut."""
        a = edit_menu_action("undo")
        if not check(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu"):
            return False
        check(a.shortcut() == QKeySequence("Ctrl+Z"), "Undo is on Ctrl+Z (%r)" % (a.shortcut().toString(),))
        report("NOTE %s" % a.text())
        a.trigger()
        QApplication.processEvents()
        return True

    def action(v, name):
        a = hold(v.findChild(QAction, name))
        require(a is not None, "the view has the %s action" % name)
        return a

    def run_action(v, name, text):
        """Triggers the view's action name, which arranges at once, and checks it reports text."""
        a = action(v, name)
        check(a.isEnabled(), "%s is enabled with the selection (%r)" % (name, selection()))
        v.setProperty("natronSceneArrangeResult", None)
        a.trigger()
        QApplication.processEvents()
        result = arrange_result()
        report("NOTE %s: %r, message %r" % (name, result, prop("natronSceneTransformMessage")))
        check(result is not None and result[0] == text and result[2] == 0,
              "%s runs %s and misses nothing (%r)" % (name, text, result))
        return result

    def settle(v):
        """Waits for the view to draw what the last command wrote, twice, so a later command
        starts from it."""
        frames = swapped()
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        check(ok, "the arranged scene is drawn")
        frames = swapped()
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)

    def flatten(source):
        probe_count[0] += 1
        path = os.path.join(fixture_dir, "probe%d.usda" % probe_count[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        out = Usd.Stage.Open(path) if os.path.isfile(path) else None
        require(out is not None, "the probe writes %s" % path)
        return out

    def cube_bounds():
        """The world bounds (min, max) of each cube in the view's input."""
        source = viewer.getInput(0)
        require(source is not None, "the Viewer has an input")
        out = flatten(source)
        cache = UsdGeom.BBoxCache(Usd.TimeCode(1), [UsdGeom.Tokens.default_, UsdGeom.Tokens.render], True)
        bounds = []
        for name in CUBES:
            prim = out.GetPrimAtPath(name)
            require(prim.IsValid(), "the output has %s" % name)
            r = cache.ComputeWorldBound(prim).ComputeAlignedRange()
            bounds.append(([float(c) for c in r.GetMin()], [float(c) for c in r.GetMax()]))
        return bounds

    def instance_positions():
        source = viewer.getInput(0)
        require(source is not None, "the Viewer has an input")
        out = flatten(source)
        prim = UsdGeom.PointInstancer(out.GetPrimAtPath(INSTANCER))
        require(bool(prim), "the output has %s" % INSTANCER)
        return [tuple(float(c) for c in p) for p in (prim.GetPositionsAttr().Get(Usd.TimeCode(1)) or [])]

    def cubes_at(bounds, xs, ys):
        """Whether each cube's centre is at xs[i], ys[i]."""
        return len(bounds) == 5 and all(
            abs(0.5 * (b[0][0] + b[1][0]) - xs[i]) <= TOL and abs(0.5 * (b[0][1] + b[1][1]) - ys[i]) <= TOL
            for i, b in enumerate(bounds))

    def instances_at(positions, xs, ys):
        return len(positions) == 5 and all(abs(p[0] - xs[i]) <= TOL and abs(p[1] - ys[i]) <= TOL for i, p in enumerate(positions))

    def wait_for(read, test):
        """read() once test(read()) holds, trying for POLL_TIMEOUT_S; the last read otherwise."""
        value = read()
        for _ in range(int(POLL_TIMEOUT_S * 2)):
            if test(value):
                break
            yield ("sleep", 500)
            value = read()
        return value

    def align_and_distribute(v, read, at, ys, what):
        """Align Min Y, Distribute X, and an Undo of each, checked on read() with at(read(), xs, ys)."""
        aligned_ys = [min(ys)] * 5
        run_action(v, "alignMinY", "Align Min Y")
        got = yield from wait_for(read, lambda r: at(r, XS, aligned_ys))
        check(at(got, XS, aligned_ys), "Align Min Y puts the %s on the lowest bottom and keeps X (%r)" % (what, got))
        yield from settle(v)
        if what == "cubes":
            save_view("m787-aligned.png")
        require(selection() == sorted(selected[0]), "the %s stay picked (%r)" % (what, selection()))

        run_action(v, "distributeX", "Distribute X")
        got = yield from wait_for(read, lambda r: at(r, DISTRIBUTED_XS, aligned_ys))
        check(at(got, DISTRIBUTED_XS, aligned_ys), "Distribute X spaces the %s' centres evenly (%r)" % (what, got))
        yield from settle(v)
        if what == "cubes":
            save_view("m787-distributed.png")

        undo()
        got = yield from wait_for(read, lambda r: at(r, XS, aligned_ys))
        check(at(got, XS, aligned_ys), "one Undo takes Distribute X back (%r)" % (got,))
        undo()
        got = yield from wait_for(read, lambda r: at(r, XS, ys))
        check(at(got, XS, ys), "one more Undo takes Align Min Y back (%r)" % (got,))
        yield from settle(v)

    selected = [[]]

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        v = view()
        key(v, Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", POLL_TIMEOUT_S)
        require(ok, "Z shows the front view (%r)" % (prop("natronSceneViewMode"),))
        frames = swapped()
        key(v, Qt.Key_A)
        ok = yield ("until", lambda: drawn_since(frames) and drawn_view() is not None, POLL_TIMEOUT_S)
        require(ok, "Frame All is applied")
        ok = yield ("until", lambda: drawn_since(frames + 1), POLL_TIMEOUT_S)
        require(ok, "the framed view is drawn")

        section("arrange menu")
        top = top_bar()
        require(top is not None, "the scene top bar is shown")
        button = hold(top.findChild(QToolButton, "sceneToolArrange"))
        require(button is not None, "the top bar has the Arrange button")
        check(not button.isVisible(), "the Arrange button is hidden with nothing picked")
        bar = tool_bar()
        require(bar is not None, "the scene tool bar is shown")
        check(bar.findChild(QToolButton, "sceneToolArrange") is None, "the left tool bar has no Arrange button")
        window = hold(v.window())

        section("cubes")
        start = cube_bounds()
        require(cubes_at(start, XS, CUBE_YS), "the cubes are where the scene puts them (%r)" % (start,))
        selected[0] = CUBES
        yield from pick_all(v, [(XS[i], CUBE_YS[i], 0.0) for i in range(5)], CUBES)
        ok = yield ("until", lambda: button.isVisible(), POLL_TIMEOUT_S)
        check(ok, "the Arrange button shows with the cubes picked")
        report("NOTE window %dx%d, top bar %dx%d" % (window.width(), window.height(), top.width(), top.height()))
        right = button.mapTo(top, QPoint(button.width(), 0)).x()
        check(button.isVisible() and right <= top.width(),
              "the Arrange button fits on the top bar (right %d of %d)" % (right, top.width()))
        check(all(w.mapTo(top, QPoint(w.width(), 0)).x() <= top.width() for w in top.findChildren(QWidget)
                  if w.isVisible() and w.parentWidget() is top),
              "every top bar control fits on it")
        top_right = top.mapTo(window, QPoint(top.width(), 0)).x()
        check(top_right <= window.width(), "the top bar fits in the window (right %d of %d)" % (top_right, window.width()))
        menu = hold(menu_of(button))
        require(menu is not None, "the Arrange button has a menu")
        menu.popup(button.mapToGlobal(QPoint(0, button.height())))
        ok = yield ("until", lambda: menu.isVisible(), POLL_TIMEOUT_S)
        names = [a.objectName() for a in menu.actions()]
        report("NOTE arrange menu %r" % (names,))
        check(ok, "the Arrange menu opens")
        check(all(n in names for n in ("alignMinX", "alignCentreY", "alignMaxZ", "alignTo", "distributeX", "distributeBy", "randomize")),
              "the Arrange menu has Align, Align To, Distribute, Distribute By and Randomize (%r)" % (names,))
        check(all(a.isEnabled() for a in menu.actions() if a.objectName().startswith("align") or a.objectName().startswith("distribute")),
              "Align and Distribute are enabled with five cubes picked")
        yield ("sleep", 300)
        if check(menu.isVisible(), "the Arrange menu is on screen for its shot"):
            save(grab(global_rect(window).united(global_rect(menu))), "m787-arrange-menu.png")
        menu.hide()
        QApplication.processEvents()
        check(action(v, "distributeByCentres").isChecked(), "Distribute By is Centres to begin with")
        check(action(v, "alignToSelectionBounds").isChecked(), "Align To is Selection Bounds to begin with")
        yield from align_and_distribute(v, cube_bounds, cubes_at, CUBE_YS, "cubes")

        section("single item")
        first = on_screen((XS[2], CUBE_YS[2], 0.0))
        picked = yield from click(v, first)
        check(picked == [CUBES[2]], "a click picks one cube (%r)" % (picked,))
        menu.popup(button.mapToGlobal(QPoint(0, button.height())))
        ok = yield ("until", lambda: menu.isVisible(), POLL_TIMEOUT_S)
        check(not action(v, "alignMinY").isEnabled() and not action(v, "distributeX").isEnabled(),
              "Align and Distribute are disabled with one item picked")
        check(action(v, "randomize").isEnabled(), "Randomize is enabled with one item picked")
        menu.hide()
        QApplication.processEvents()

        section("instances")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        modify = app.createNode("USDModifyPointInstances", -1, None, props)
        require(modify is not None, "create USDModifyPointInstances", plugin_problem("USDModifyPointInstances"))
        modify.setPosition(0, 150)
        recorded = modify.getParam("recordedEdits")
        require(recorded is not None, "USDModifyPointInstances has the recordedEdits parameter")
        source = viewer.getInput(0)
        require(source is not None and modify.connectInput(0, source), "connect the USDModifyPointInstances to the Viewer's input")
        frames = swapped()
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, modify), "connect the Viewer to the USDModifyPointInstances")
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        require(ok, "the view shows the node's output")
        v = view()
        instances_button = hold(bar.findChild(QAbstractButton, "sceneSelectInstances"))
        require(instances_button is not None, "the scene tool bar has the Instances button")
        instances_button.click()
        QApplication.processEvents()
        require(level.getValue() == LEVEL_INSTANCES, "the Instances button sets the selection level (%r)" % level.getValue())
        start = instance_positions()
        require(instances_at(start, XS, INSTANCE_YS), "the instances are where the scene puts them (%r)" % (start,))
        wanted = ["%s<%d>" % (INSTANCER, i) for i in range(5)]
        selected[0] = wanted
        yield from pick_all(v, [(XS[i], INSTANCE_YS[i], 0.0) for i in range(5)], wanted)
        before = recorded.getValue()
        yield from align_and_distribute(v, instance_positions, instances_at, INSTANCE_YS, "instances")
        check(recorded.getValue() == before, "the Undos put Recorded Edits back (%r)" % (recorded.getValue(),))

        section("randomize")
        yield from pick_all(v, [(XS[i], INSTANCE_YS[i], 0.0) for i in range(5)], wanted)
        action(v, "randomize").trigger()
        QApplication.processEvents()
        dialog = None
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QDialog) and w.objectName() == "sceneArrangeDialog" and w.isVisible():
                dialog = hold(w)
        require(dialog is not None, "Randomize... opens the Randomize popup")
        fields = dict((name, hold(dialog.findChild(QDoubleSpinBox, name))) for name in
                      ("translateX", "translateY", "translateZ", "rotateX", "rotateY", "rotateZ", "uniformScaleMin", "uniformScaleMax"))
        up_axis_only = hold(dialog.findChild(QCheckBox, "upAxisOnly"))
        seed = hold(dialog.findChild(QSpinBox, "seed"))
        apply_button = hold(dialog.findChild(QPushButton, "apply"))
        reroll_button = hold(dialog.findChild(QPushButton, "reroll"))
        require(all(f is not None for f in fields.values()) and up_axis_only is not None and seed is not None
                and apply_button is not None and reroll_button is not None,
                "the popup has translate, rotate, Up Axis Only, uniform scale, Seed, Apply and Re-roll")
        fields["translateX"].setValue(1.0)
        fields["translateZ"].setValue(1.0)
        up_axis_only.setChecked(True)
        check(fields["rotateY"].isEnabled() and not fields["rotateX"].isEnabled() and not fields["rotateZ"].isEnabled(),
              "Up Axis Only leaves only Rotate Y to fill")
        yield ("sleep", 300)
        if check(dialog.isVisible(), "the Randomize popup is on screen for its shot"):
            save(grab(global_rect(window).united(dialog.frameGeometry())), "m787-randomize.png")
        before = recorded.getValue()
        apply_button.click()
        QApplication.processEvents()
        first = recorded.getValue()
        check(first != before and arrange_result() is not None and arrange_result()[0] == "Randomize",
              "Apply randomizes the instances (%r)" % (arrange_result(),))
        seed_before = seed.value()
        reroll_button.click()
        QApplication.processEvents()
        check(seed.value() == seed_before + 1, "Re-roll moves to the next seed (%d)" % seed.value())
        check(recorded.getValue() not in (before, first), "Re-roll draws again")
        undo()
        check(recorded.getValue() == before, "one Undo takes the Apply and its Re-roll back (%r)" % (recorded.getValue(),))
        dialog.close()
        QApplication.processEvents()

        level.setValue(original_level)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        from guitest import finish
        finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
