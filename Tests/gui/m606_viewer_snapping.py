"""Snapping of the 3D view's handle drags: the snap button and its menu, grid snapping of a prim's
translate and of a GeoEdit point drag, Ctrl for rotate increments, and the snap hold key.

Graph: USDLight Key (Prim Path /Key, translate 3 1 0) into Viewer1, then GeoPrimitive (cube) into
GeoEdit Edit into Viewer1. Navigation uses the Maya preset.

Checks:
  - the snap mode preference defaults to Increments and the translate step to 0.1;
  - the left bar's snap button turns the Viewer 3D Snap preference on and off, and its menu holds
    snap, snapGrid, snapIncrements and the three step fields;
  - a double click on the light's guide targets it; with grid snapping on, a drag of its X arrow
    leaves translate X on a multiple of the grid spacing the drag used (natronSceneSnapGridSpacing),
    Y and Z unchanged;
  - with snapping off, a drag of the X ring with Ctrl held during the moves turns rotate X by a
    multiple of 15 degrees;
  - with snapping off, a drag of the X ring whose Ctrl is pressed after the last move, then the
    mouse released, still commits a multiple of 15 degrees;
  - with snapping off, the snap hold key held through a drag snaps it to the grid, and its release
    after the drag leaves the view mode alone; tapped without a drag it picks the perspective view;
  - with grid snapping on, a drag of the X arrow of the cube's picked points leaves their centre on
    a grid multiple.

Key events go straight to the SceneViewport, since an inactive window drops shortcuts.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 3.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
MAYA_PRESET = 1
LIGHT = "/Key"
TRANSLATE_X = 0
ROTATE_X = 3
SNAP_GRID = 0
SNAP_INCREMENTS = 1
DEFAULT_TRANSLATE_STEP = 0.1
ROTATE_STEP = 15.0
TOL = 1e-4

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QDoubleSpinBox, QWidget

    from guitest import check, double_click, edit_target, finish, plugin_problem, report, require, run, section, shot, widgets_of

    settings = NatronEngine.natron.getSettings()

    def preference(name):
        param = settings.getParam(name)
        require(param is not None, "Preferences have a %s parameter" % name)
        return param

    navigation = preference("viewer3DNavigation")
    handle_size = preference("viewer3DHandleSize")
    snap = preference("viewer3DSnap")
    snap_mode = preference("viewer3DSnapMode")
    rotate_step = preference("viewer3DSnapRotateStep")
    translate_step = preference("viewer3DSnapTranslateStep")
    originals = [(p, p.getValue()) for p in (navigation, handle_size, snap, snap_mode, rotate_step)]
    navigation.setValue(MAYA_PRESET)
    handle_size.setValue(1.0)
    snap.setValue(False)
    snap_mode.setValue(SNAP_GRID)
    rotate_step.setValue(ROTATE_STEP)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    key_light = make("USDLight", "Key", 0, 0)
    key_light.getParam("primPath").setValue(LIGHT)
    key_light.getParam("translate").set(3.0, 1.0, 0.0)
    light_translate = key_light.getParam("translate")
    light_rotate = key_light.getParam("rotate")
    primitive = make("GeoPrimitive", "Cube", 300, 0)
    primitive.getParam("type").setValue(2)
    primitive.getParam("cubeSubdivisions").set(1, 1, 1)
    geo_edit = make("GeoEdit", "Edit", 300, 120)
    require(geo_edit.connectInput(0, primitive), "connect Cube into Edit")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 300)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def control(name):
        bars = [w for w in QApplication.allWidgets() if w.objectName() == "sceneToolBar"]
        if not bars:
            return None
        _held.append(bars[0])
        found = [w for w in bars[0].findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def guides():
        value = prop("natronSceneGuides")
        return dict((str(e[0]), QPoint(int(round(float(e[2]))), int(round(float(e[3]))))) for e in value or [])

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def origin():
        value = prop("natronSceneTransformFrame")
        return [float(x) for x in value][0:3] if value and len(value) == 12 else []

    def spacing():
        value = prop("natronSceneSnapGridSpacing")
        return float(value) if value is not None else 0.0

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, modifiers))

    def click(v, pos, modifiers=Qt.NoModifier):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def send_key(v, kind, k, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QKeyEvent(kind, k, modifiers))
        QApplication.processEvents()

    def drag_handle(v, handle, offset, move_modifiers=Qt.NoModifier, during=None, steps=10):
        """Drags handle by offset: a plain press, then
        moves with move_modifiers. during() runs after the first move."""
        pixels = handles()
        if handle not in pixels:
            return False
        start = pixels[handle]
        end = start + offset
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton, move_modifiers)
            if i == 1 and during is not None:
                during()
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, move_modifiers)
        QApplication.processEvents()
        return True

    def drag_handle_ctrl_late(v, handle, offset, steps=10):
        """Drags handle by offset with no modifier, then presses Ctrl after the last move and
        releases the mouse with Ctrl still down."""
        pixels = handles()
        if handle not in pixels:
            return False
        start = pixels[handle]
        end = start + offset
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        send_key(v, QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)
        send_key(v, QEvent.KeyRelease, Qt.Key_Control)
        QApplication.processEvents()
        return True

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def wait_scene(what):
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene is drawn again within %ds after %s (%r)" % (POLL_TIMEOUT_S, what, prop("natronSceneError")))
        yield settle()
        return ok

    def values(param):
        return [param.getValue(i) for i in range(param.getNumDimensions())]

    def on_multiple(value, step):
        if step <= 0:
            return False
        ratio = value / step
        return abs(ratio - round(ratio)) <= TOL * max(1.0, abs(ratio))

    def steps():
        require(viewer.connectInput(0, key_light), "connect the Viewer to Key")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        send_key(v, QEvent.KeyPress, Qt.Key_A)
        send_key(v, QEvent.KeyRelease, Qt.Key_A)
        yield settle()

        section("Snapping defaults")
        check(snap_mode.getDefaultValue() == SNAP_INCREMENTS,
              "the snap mode defaults to Increments (got %r)" % (snap_mode.getDefaultValue(),))
        check(abs(translate_step.getDefaultValue() - DEFAULT_TRANSLATE_STEP) < TOL,
              "the translate step defaults to 0.1 (got %r)" % (translate_step.getDefaultValue(),))

        section("The snap button and menu")
        button = control("sceneToolSnap")
        require(button is not None, "the left bar has a snap button")
        check(button.isEnabled() and not button.isChecked(), "the snap button is enabled and shows snapping off")
        button.click()
        yield settle()
        check(bool(snap.getValue()) and bool(prop("natronSceneSnap")), "the snap button turns snapping on")
        check(button.isChecked(), "the snap button shows snapping on")
        button.click()
        yield settle()
        check(not snap.getValue() and not prop("natronSceneSnap"), "a second click turns it off")
        menu = button.menu()
        if check(menu is not None and menu.objectName() == "sceneToolSnapMenu", "the snap button has its menu"):
            _held.append(menu)
            menu.aboutToShow.emit()
            names = [a.objectName() for a in menu.actions()]
            report("NOTE snap menu %r" % (names,))
            for wanted in ("snap", "snapGrid", "snapIncrements"):
                check(wanted in names, "the snap menu has %s" % wanted)
            boxes = dict((b.objectName(), b) for b in button.findChildren(QDoubleSpinBox))
            for wanted in ("snapTranslateStep", "snapRotateStep", "snapScaleStep"):
                check(wanted in boxes, "the snap menu has the %s field" % wanted)
            if "snapRotateStep" in boxes:
                check(abs(boxes["snapRotateStep"].value() - ROTATE_STEP) < TOL, "the rotate step field shows the preference")
            increments = [a for a in menu.actions() if a.objectName() == "snapIncrements"]
            if increments:
                increments[0].trigger()
                QApplication.processEvents()
                check(snap_mode.getValue() == 1 and prop("natronSceneSnapMode") == "increments", "Increments sets the snap mode")
                grid = [a for a in menu.actions() if a.objectName() == "snapGrid"][0]
                grid.trigger()
                QApplication.processEvents()
                check(snap_mode.getValue() == SNAP_GRID and prop("natronSceneSnapMode") == "grid", "Grid sets it back")
            menu.popup(button.mapToGlobal(QPoint(button.width(), 0)))
            yield ("sleep", SETTLE_MS)
            shot("m606-snap-menu.png")
            menu.close()
            yield settle()

        section("Grid snapping of a prim's translate")
        point = guides().get(LIGHT)
        require(point is not None, "the light's guide is drawn")
        double_click(v, point)
        ok = yield ("until", lambda: edit_target(view()) == [LIGHT], POLL_TIMEOUT_S)
        require(ok and selection() == [LIGHT], "a double click on the light's guide selects and targets it (got %r, %r)"
                % (selection(), edit_target(view())))
        translate_button = control("sceneToolTranslate")
        require(translate_button is not None, "the left bar has a Translate button")
        translate_button.click()
        yield settle()
        snap.setValue(True)
        yield settle()
        before = values(light_translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(97.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the snapped X arrow drag")
        after = values(light_translate)
        step = spacing()
        report("NOTE translate %r -> %r, grid spacing %r" % (before, after, step))
        check(step > 0 and on_multiple(after[0], step), "translate X lands on a grid multiple (%r, spacing %r)" % (after[0], step))
        check(abs(after[0] - before[0]) > TOL, "the drag moved the light")
        check(abs(after[1] - before[1]) < TOL and abs(after[2] - before[2]) < TOL, "Y and Z are unchanged")

        section("Ctrl for rotate increments")
        snap.setValue(False)
        rotate_button = control("sceneToolRotate")
        require(rotate_button is not None, "the left bar has a Rotate button")
        rotate_button.click()
        yield settle()
        light_rotate.set(0.0, 0.0, 0.0)
        yield from wait_scene("resetting rotate")
        turned = False
        for offset in (QPointF(0.0, 83.0), QPointF(83.0, 0.0)):
            check(drag_handle(v, ROTATE_X, offset, Qt.ControlModifier), "the X ring is drawn")
            yield from wait_scene("the Ctrl X ring drag")
            rx = values(light_rotate)[0]
            report("NOTE Ctrl ring drag by %r: rotate X %r" % ((offset.x(), offset.y()), rx))
            if abs(rx) > TOL:
                turned = True
                check(on_multiple(rx, ROTATE_STEP), "Ctrl turns rotate X in %g degree steps (%r)" % (ROTATE_STEP, rx))
                break
        check(turned, "a Ctrl drag of the X ring turns the light")

        light_rotate.set(0.0, 0.0, 0.0)
        yield from wait_scene("resetting rotate")
        turned = False
        for offset in (QPointF(0.0, 83.0), QPointF(83.0, 0.0)):
            check(drag_handle_ctrl_late(v, ROTATE_X, offset), "the X ring is drawn")
            yield from wait_scene("the late Ctrl X ring drag")
            rx = values(light_rotate)[0]
            report("NOTE late Ctrl ring drag by %r: rotate X %r" % ((offset.x(), offset.y()), rx))
            if abs(rx) > TOL:
                turned = True
                check(on_multiple(rx, ROTATE_STEP), "Ctrl pressed after the last move snaps the commit to %g degree steps (%r)" % (ROTATE_STEP, rx))
                break
        check(turned, "a drag with Ctrl pressed after the last move turns the light")

        section("The snap hold key")
        translate_button.click()
        yield settle()
        mode_before = prop("natronSceneViewMode")
        light_translate.set(3.0, 1.0, 0.0)
        yield from wait_scene("resetting translate")

        def hold():
            send_key(v, QEvent.KeyPress, Qt.Key_V)

        check(drag_handle(v, TRANSLATE_X, QPointF(-71.0, 0.0), during=hold), "the X arrow is drawn")
        check(bool(prop("natronSceneSnapHeld")) and bool(prop("natronSceneSnap")), "holding the key turns snapping on")
        send_key(v, QEvent.KeyRelease, Qt.Key_V)
        yield from wait_scene("the held-key X arrow drag")
        after = values(light_translate)
        step = spacing()
        report("NOTE held-key translate %r, grid spacing %r" % (after, step))
        check(abs(after[0] - 3.0) > TOL and on_multiple(after[0], step), "the held key snaps the drag to the grid (%r)" % (after[0],))
        check(not prop("natronSceneSnapHeld") and not prop("natronSceneSnap"), "its release turns snapping back off")
        check(prop("natronSceneViewMode") == mode_before, "its release after a drag leaves the view mode (%r)" % (prop("natronSceneViewMode"),))
        send_key(v, QEvent.KeyPress, Qt.Key_Z)
        send_key(v, QEvent.KeyRelease, Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        check(ok, "Z picks the front view")
        send_key(v, QEvent.KeyPress, Qt.Key_V)
        send_key(v, QEvent.KeyRelease, Qt.Key_V)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "perspective", PICK_TIMEOUT_S)
        check(ok, "a tap of the key without a drag picks the perspective view (%r)" % (prop("natronSceneViewMode"),))

        section("Grid snapping of a GeoEdit point drag")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, geo_edit), "connect the Viewer to Edit")
        yield from wait_scene("showing the cube")
        v = view()
        QMetaObject.invokeMethod(v, "clearEditTarget")
        send_key(v, QEvent.KeyPress, Qt.Key_A)
        send_key(v, QEvent.KeyRelease, Qt.Key_A)
        yield settle()
        points_button = control("geoPickPoints")
        require(points_button is not None, "the left bar has a Points button")
        points_button.click()
        ok = yield ("until", lambda: prop("natronGeoPickMode") == "points", PICK_TIMEOUT_S)
        require(ok, "Points mode is on")
        start, end = QPoint(3, 3), QPoint(v.width() - 4, v.height() - 4)
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        ok = yield ("until", lambda: int(prop("natronGeoSelectionCount") or 0) >= 1, PICK_TIMEOUT_S)
        require(ok, "a marquee picks the cube's points")
        translate_button.click()
        ok = yield ("until", lambda: TRANSLATE_X in handles(), PICK_TIMEOUT_S)
        require(ok, "the picked points have a translate handle without a double click")
        snap.setValue(True)
        yield settle()
        before = origin()
        extent = max(40.0, v.width() / 5.0)
        check(drag_handle(v, TRANSLATE_X, QPointF(extent, 0.0)), "the points' X arrow is drawn")
        yield from wait_scene("the snapped point drag")
        ok = yield ("until", lambda: len(origin()) == 3 and abs(origin()[0] - before[0]) > TOL, PICK_TIMEOUT_S)
        after = origin()
        step = spacing()
        report("NOTE point centre %r -> %r, grid spacing %r, edits %r" % (before, after, step, geo_edit.getParam("edits").getValue()[:120]))
        check(ok, "the drag moved the points")
        check(len(after) == 3 and on_multiple(after[0], step), "the points' centre lands on a grid multiple along X")
        check(len(after) == 3 and abs(after[1] - before[1]) < TOL and abs(after[2] - before[2]) < TOL, "the points move along X only")
        shot("m606-point-drag.png")

        for param, value in originals:
            param.setValue(value)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
