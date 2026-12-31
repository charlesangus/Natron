"""The 3D view's combined transform handle: its parts, space, pivot, size, persistent and detached
options, K to key the target's transform knobs, and the handle's own menu. With the node handle
tool on Edit, World and Local Space turn its arrows, Selection Centre and Edited Pivot move it,
and Parent Space about Edited Pivot writes one translate value per arrow drag.

Graph: USDLight Key (Prim Path /Key, translate 3 1 0) and USDRead(scene-reference.usda) into USDMerge
Merge, into USDEditTransform Edit (pattern /World/Box, Replace mode), into Viewer1, with the Maya
navigation preset (plain Middle drag is free). The light /Key is placed by Key's own transform
knobs; the box /World/Box by Edit's, which has a pivot knob. Prims get handles by being targeted
with a double click, which selects and opens the node that places them.

Handles are read from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis, kind 0
translate, 1 rotate, 2 scale, 3 plane, and 12 the centre box) and the frame from
natronSceneTransformFrame (origin, then X, Y and Z axes).
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
GRID_COLUMNS = 24
GRID_ROWS = 14
MAYA_PRESET = 1
LIGHT = "/Key"
BOX = "/World/Box"
MODE_REPLACE = 1
TRANSLATE_X = 0
ROTATE_X = 3
SCALE_X = 6
UNIFORM_SCALE = 12
COMBINED_KINDS = [0, 1, 2, 3, 4]
TOL = 1e-6

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    from guitest import (FIXTURES, check, class_name, double_click, edit_target, finish, menu_of, plugin_problem, report,
                         require, run, section, shot, widgets_of)

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    handle_size = settings.getParam("viewer3DHandleSize")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(handle_size is not None, "Preferences have a viewer3DHandleSize parameter")
    original_navigation = navigation.getValue()
    original_handle_size = handle_size.getValue()
    navigation.setValue(MAYA_PRESET)
    handle_size.setValue(1.0)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    key_light = make("USDLight", "Key", 0, 0)
    key_light.getParam("primPath").setValue("/Key")
    key_light.getParam("translate").set(3.0, 1.0, 0.0)
    usd = make("USDRead", "Read", 300, 0)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    merge = make("USDMerge", "Merge", 150, 120)
    require(merge.connectInput(0, key_light), "connect Key into Merge")
    require(merge.connectInput(1, usd), "connect Read into Merge")
    edit = make("USDEditTransform", "Edit", 150, 240)
    edit.getParam("primPattern").setValue(BOX)
    edit.getParam("mode").setValue(MODE_REPLACE)
    require(edit.connectInput(0, merge), "connect Merge into Edit")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 400)
    light_translate = key_light.getParam("translate")
    light_rotate = key_light.getParam("rotate")
    light_knobs = [key_light.getParam(n) for n in ("translate", "rotate", "scale", "uniformScale")]
    light_scale = key_light.getParam("scale")
    light_uniform = key_light.getParam("uniformScale")
    edit_knobs = [edit.getParam(n) for n in ("translate", "rotate", "scale", "uniformScale")]
    edit_translate = edit.getParam("translate")
    edit_pivot = edit.getParam("pivot")
    edit_rotate = edit.getParam("rotate")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def tab():
        tabs = widgets_of("ViewerTab")
        if tabs:
            _held.append(tabs[0])
            return tabs[0]
        return None

    def control(bar_name, name):
        t = tab()
        b = t.findChild(QWidget, bar_name) if t is not None else None
        if b is None:
            return None
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def bar_menu_action(button_name, text):
        button = control("sceneToolBar", button_name)
        menu = button.menu() if button is not None else None
        if menu is None:
            return None
        _held.append(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                _held.append(action)
                return action
        return None

    def view_action(name):
        v = view()
        found = [a for a in v.findChildren(QAction) if a.objectName() == name] if v is not None else []
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def guides():
        value = prop("natronSceneGuides")
        return dict((str(e[0]), QPoint(int(round(float(e[2]))), int(round(float(e[3]))))) for e in value or [])

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def frame():
        value = prop("natronSceneTransformFrame")
        return [float(x) for x in value] if value else []

    def origin():
        f = frame()
        return f[0:3] if len(f) == 12 else []

    def tool():
        return str(prop("natronSceneTransformTool"))

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def click(v, pos, modifiers=Qt.NoModifier):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        return selection()

    def drag(v, start, end, button=Qt.LeftButton, steps=10):
        mouse(v, QEvent.MouseButtonPress, start, button, button)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, button)
        mouse(v, QEvent.MouseButtonRelease, end, button, Qt.NoButton)
        QApplication.processEvents()

    def drag_handle(v, handle, offset):
        pixels = handles()
        if handle not in pixels:
            return False
        start = pixels[handle]
        drag(v, start, start + offset)
        return True

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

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

    def near(a, b, tol=TOL):
        return abs(a - b) <= tol * max(1.0, abs(b))

    def close(a, b, tol=1e-4):
        return len(a) == len(b) and all(abs(x - y) <= tol * max(1.0, abs(y)) for x, y in zip(a, b))

    def changed(a, b):
        return any(abs(x - y) > 1e-4 for x, y in zip(a, b))

    def edit_undo():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            report("NOTE undoing %r" % (a.text(),))
                            a.trigger()
                            QApplication.processEvents()
                            return True
        return False

    def keyed_at(param, time):
        return all(param.getIsAnimated(d) and param.getKeyIndex(time, d) >= 0 for d in range(param.getNumDimensions()))

    def target(v, point, paths):
        """Double-clicks point; True when that targets paths. The target is cleared first, so a
        target left from an earlier step cannot pass for this one."""
        QMetaObject.invokeMethod(v, "clearEditTarget")
        QApplication.processEvents()
        double_click(v, point)
        ok = yield ("until", lambda: edit_target(view()) == sorted(paths), POLL_TIMEOUT_S)
        return ok

    def select_light(v):
        point = guides().get(LIGHT)
        if point is None:
            return False
        ok = yield from target(v, point, [LIGHT])
        return ok

    def handle_extent():
        pixels = handles()
        if UNIFORM_SCALE not in pixels or SCALE_X not in pixels:
            return 0.0
        d = pixels[SCALE_X] - pixels[UNIFORM_SCALE]
        return math.hypot(d.x(), d.y())

    def open_popup(v, pos, state):
        def opener():
            mouse(v, QEvent.MouseButtonPress, pos, Qt.RightButton, Qt.RightButton)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, QPoint(int(pos.x()), int(pos.y())),
                                      v.mapToGlobal(QPoint(int(pos.x()), int(pos.y()))), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, opener)

    def steps():
        require(viewer.connectInput(0, edit), "connect the Viewer to Edit")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        key(v, Qt.Key_A)
        yield settle()

        # Where the box is drawn, with the select tool.
        sx = max(1, v.width() // GRID_COLUMNS)
        sy = max(1, v.height() // GRID_ROWS)
        on_box = []
        for row in range(GRID_ROWS):
            for column in range(GRID_COLUMNS):
                p = QPoint(sx // 2 + column * sx, sy // 2 + row * sy)
                if click(v, p) == [BOX]:
                    on_box.append(p)
            yield ("sleep", 0)
        require(on_box, "the grid finds %s" % BOX)
        cx = sum(p.x() for p in on_box) / float(len(on_box))
        cy = sum(p.y() for p in on_box) / float(len(on_box))
        box_point = min(on_box, key=lambda p: abs(p.x() - cx) + abs(p.y() - cy))

        section("The transform tool")
        app.clearSelection()
        light_point = guides().get(LIGHT)
        require(light_point is not None and click(v, light_point) == [LIGHT], "a click on the light's guide selects it (got %r)"
                % (selection(),))
        ok = yield from select_light(v)
        require(ok, "a double click on the light's guide targets it (got %r)" % (edit_target(view()),))
        check(sorted(n.getScriptName() for n in app.getSelectedNodes()) == ["Key"],
              "and selects Key, which places it (%r)" % ([n.getScriptName() for n in app.getSelectedNodes()],))
        button = control("sceneToolBar", "sceneToolTransform")
        require(button is not None, "the left bar has a Transform button")
        button.click()
        yield settle()
        check(tool() == "transform", "the Transform button picks the transform tool (got %r)" % (tool(),))
        check(button.isChecked(), "the Transform button shows checked")
        check("Transform" in button.toolTip(), "the Transform button has a tooltip (%r)" % (button.toolTip(),))
        key(v, Qt.Key_E)
        key(v, Qt.Key_Y)
        check(tool() == "transform", "Y from Scale picks the transform tool (got %r)" % (tool(),))
        yield settle()
        kinds = sorted(set(min(h // 3, 4) for h in handles()))
        check(kinds == COMBINED_KINDS, "the combined handle draws every kind of part (kinds %r)" % (kinds,))
        check(UNIFORM_SCALE in handles(), "the combined handle draws the centre box")
        shot("m603-combined-handle.png")

        before = values(light_translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(80.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the X arrow drag")
        after = values(light_translate)
        report("NOTE translate %r -> %r" % (before, after))
        check(changed(after, before) and near(after[1], before[1], 1e-4) and near(after[2], before[2], 1e-4),
              "a drag of the X arrow changes Key's translate along X only")

        before = values(light_rotate)
        for offset in (QPointF(0.0, 80.0), QPointF(80.0, 0.0)):
            check(drag_handle(v, ROTATE_X, offset), "the X ring is drawn")
            yield from wait_scene("the X ring drag")
            if changed(values(light_rotate), before):
                break
        report("NOTE rotate %r -> %r" % (before, values(light_rotate)))
        check(changed(values(light_rotate), before), "a drag of the X ring changes Key's rotate")

        scale_before = values(light_scale)
        uniform_before = light_uniform.getValue()
        check(drag_handle(v, UNIFORM_SCALE, QPointF(40.0, 0.0)), "the centre box is drawn")
        yield from wait_scene("the centre box drag")
        report("NOTE uniform scale %r -> %r, scale %r -> %r" % (uniform_before, light_uniform.getValue(), scale_before, values(light_scale)))
        check(light_uniform.getValue() > 1.05 * uniform_before, "a drag of the centre box grows Key's uniform scale")
        check(close(values(light_scale), scale_before), "and leaves Key's three scales as they were")
        check(edit_undo(), "Edit > Undo is available after the centre box drag")
        yield from wait_scene("the undo of the centre box drag")
        check(near(light_uniform.getValue(), uniform_before, 1e-6), "one Undo restores Key's uniform scale (%r)" % (light_uniform.getValue(),))

        section("Space and pivot from the bar")
        parent = bar_menu_action("sceneToolSpace", "Parent Space")
        if check(parent is not None, "the bar's Space menu lists Parent Space"):
            parent.trigger()
            yield settle()
            check(prop("natronSceneTransformSpace") == "parent", "Parent Space from the bar sets the view's space (%r)"
                  % (prop("natronSceneTransformSpace"),))
        pivot_texts = []
        pivot_menu = control("sceneToolBar", "sceneToolPivot")
        if pivot_menu is not None and pivot_menu.menu() is not None:
            _held.append(pivot_menu.menu())
            pivot_menu.menu().aboutToShow.emit()
            pivot_texts = [a.text().replace("&", "") for a in pivot_menu.menu().actions()]
        check(pivot_texts == ["Selection Centre Pivot", "Current Prim Pivot", "Edited Pivot"], "the bar's Pivot menu lists the pivots (%r)" % (pivot_texts,))

        key(v, Qt.Key_Escape)
        yield settle()
        state = {}
        centre = QPointF(v.rect().center())
        open_popup(v, centre, state)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if check(ok, "a right-click away from the handle opens the context menu"):
            popup = QApplication.activePopupWidget()
            check(popup.objectName() != "sceneHandleMenu", "it is the general context menu")
            transform = [a for a in popup.actions() if a.text().replace("&", "") == "Transform"]
            submenu = menu_of(transform[0]) if transform else None
            if check(submenu is not None, "the context menu has a Transform submenu"):
                checked = [a.text().replace("&", "") for a in submenu.actions() if a.isCheckable() and a.isChecked()]
                report("NOTE Transform submenu checked %r" % (checked,))
                check("Parent Space" in checked, "the context menu shows Parent Space, as the bar set it")
                check("Transform Tool" in [a.text().replace("&", "") for a in submenu.actions()], "the submenu lists the Transform Tool")
            QTest.keyClick(popup, Qt.Key_Escape)
        ok = yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        check(ok, "Esc closes the context menu")
        world = view_action("world")
        if world is not None:
            world.trigger()
        check(prop("natronSceneTransformSpace") == "world", "back to World Space")

        section("Handle size")
        ok = yield from select_light(v)
        require(ok, "the light is targeted again")
        button.click()
        yield settle()
        extent = handle_extent()
        key(v, Qt.Key_Plus, Qt.ShiftModifier)
        yield settle()
        scale = float(prop("natronSceneTransformHandleScale") or 0.0)
        check(near(scale, 1.25, 1e-6), "Shift and + makes the handle 1.25 times larger (%r)" % (scale,))
        check(handle_extent() > 1.15 * extent, "the drawn handle grows (%g -> %g)" % (extent, handle_extent()))
        check(near(handle_size.getValue(), 1.25, 1e-6), "the size is saved in the Preferences (%r)" % (handle_size.getValue(),))
        key(v, Qt.Key_Minus)
        yield settle()
        scale = float(prop("natronSceneTransformHandleScale") or 0.0)
        check(near(scale, 1.0, 1e-6), "- brings it back (%r)" % (scale,))

        section("K keys the transform knobs")
        time = app.timelineGetTime()
        check(not any(p.getIsAnimated(0) for p in light_knobs), "Key's transform knobs start unanimated")
        key(v, Qt.Key_K)
        yield settle()
        keyed = [keyed_at(p, time) for p in light_knobs]
        check(all(keyed), "K keys Key's translate, rotate, scale and uniform scale at frame %r (%r)" % (time, keyed))
        check(edit_undo(), "Edit > Undo is available after K")
        yield settle()
        check(not any(p.getIsAnimated(0) for p in light_knobs), "one Undo removes the keys")

        section("Persistent and detached")
        persistent = view_action("persistent")
        require(persistent is not None, "the view has a Persistent action")
        persistent.trigger()
        yield settle()
        check(bool(prop("natronSceneTransformPersistent")), "Persistent is on")
        kept = origin()
        double_click(v, QPoint(2, 2))
        app.clearSelection()
        yield settle()
        check(selection() == [] and edit_target(v) == [], "a double click on nothing clears the selection and the target (%r, %r)"
              % (selection(), edit_target(v)))
        check(handles() != {} and close(origin(), kept), "the persistent handle stays on the light (%r, %r, %d handles drawn)" % (origin(), kept, len(handles())))
        persistent.trigger()
        yield settle()
        check(not prop("natronSceneTransformPersistent") and handles() == {}, "Persistent off: no selection, no handle")

        ok = yield from select_light(v)
        require(ok, "the light is targeted again")
        yield settle()
        yield ("until", lambda: len(origin()) == 3, POLL_TIMEOUT_S)
        at_light = origin()
        key(v, Qt.Key_Apostrophe)
        yield settle()
        check(bool(prop("natronSceneTransformDetached")), "' detaches the handle")
        ok = yield from target(v, box_point, [BOX])
        yield settle()
        check(ok and selection() == [BOX], "a double click targets the box (%r, %r)" % (selection(), edit_target(v)))
        check(close(origin(), at_light), "the detached handle stays where it was (%r, %r)" % (origin(), at_light))
        key(v, Qt.Key_Apostrophe)
        yield settle()
        yield ("until", lambda: not close(origin(), at_light), POLL_TIMEOUT_S)
        check(not prop("natronSceneTransformDetached") and not close(origin(), at_light), "' again puts the handle back on the box")

        section("K keys what a drag would write")
        check(edit_target(v) == [BOX], "the box alone is targeted (%r)" % (edit_target(v),))
        key(v, Qt.Key_K)
        yield settle()
        check(all(keyed_at(p, time) for p in edit_knobs), "K keys the knobs of Edit, which places the box")
        check(edit_undo(), "Edit > Undo is available after K on Edit")
        yield settle()
        check(not any(p.getIsAnimated(0) for p in edit_knobs), "one Undo removes Edit's keys")

        section("Local space on several prims")
        local = view_action("local")
        require(local is not None, "the view has a Local Space action")
        local.trigger()
        yield settle()
        light_point = guides().get(LIGHT)
        require(light_point is not None, "the light's guide is drawn")
        click(v, light_point, Qt.ShiftModifier)
        yield settle()
        check(selection() == sorted([LIGHT, BOX]), "Shift and a click on the light adds it to the selection (%r)" % (selection(),))
        ok = yield from target(v, light_point, [LIGHT, BOX])
        check(ok, "a double click on the light, which is in the selection, targets both prims (%r)" % (edit_target(view()),))
        check(selection() == sorted([LIGHT, BOX]), "and keeps both selected (%r)" % (selection(),))
        light_before = values(light_translate)
        light_rotate_before = values(light_rotate)
        edit_before = values(edit_translate)
        edit_rotate_before = values(edit_rotate)
        for offset in (QPointF(0.0, 80.0), QPointF(80.0, 0.0)):
            check(drag_handle(v, ROTATE_X, offset), "the X ring is drawn on the two prims")
            yield from wait_scene("the local ring drag on the two prims")
            if changed(values(light_rotate), light_rotate_before):
                break
        report("NOTE local turn: Key translate %r -> %r, Edit translate %r -> %r" % (light_before, values(light_translate), edit_before, values(edit_translate)))
        check(changed(values(light_rotate), light_rotate_before) and changed(values(edit_rotate), edit_rotate_before), "the ring drag turns the light and the box")
        check(close(values(light_translate), light_before, 1e-3) and close(values(edit_translate), edit_before, 1e-3),
              "each turns about its own origin, so neither moves")
        check(edit_undo(), "Edit > Undo is available after the local ring drag")
        yield from wait_scene("the undo of the local ring drag")
        check(close(values(edit_rotate), edit_rotate_before, 1e-3), "one Undo turns the box back")
        if world is not None:
            world.trigger()
        # The Selection Centre handle sits between the light and the box, and its rings reach
        # over the box: a click there grabs the handle instead of picking the box.
        current = view_action("currentPrim")
        require(current is not None, "the view has a Current Prim Pivot action")
        current.trigger()
        yield settle()
        yield ("until", lambda: close(origin(), values(light_translate), 1e-3), POLL_TIMEOUT_S)
        check(close(origin(), values(light_translate), 1e-3), "Current Prim Pivot puts the handle on the light (%r, %r)" % (origin(), values(light_translate)))
        click(v, box_point)
        yield settle()
        check(selection() == [BOX], "the box alone is selected again (%r)" % (selection(),))
        ok = yield from target(v, box_point, [BOX])
        check(ok, "a double click on the box, now selected alone, targets it alone (%r)" % (edit_target(view()),))

        section("Pivot-move mode")
        current = view_action("currentPrim")
        if current is not None:
            current.trigger()
        yield settle()
        pivot_before = values(edit_pivot)
        start = origin()
        key(v, Qt.Key_Insert)
        yield settle()
        check(bool(prop("natronSceneTransformPivotMode")), "Insert turns pivot-move mode on")
        shot("m603-pivot-mode.png")
        check(drag_handle(v, TRANSLATE_X, QPointF(80.0, 0.0)), "the X arrow is drawn in pivot mode")
        yield from wait_scene("the pivot-mode drag")
        moved = origin()
        report("NOTE pivot %r -> %r, handle %r -> %r" % (pivot_before, values(edit_pivot), start, moved))
        check(changed(values(edit_pivot), pivot_before), "the drag writes Edit's pivot")
        check(prop("natronSceneTransformPivot") == "edited", "the pivot becomes Edited Pivot (%r)" % (prop("natronSceneTransformPivot"),))
        check(changed(moved, start), "the handle moves with the pivot")
        key(v, Qt.Key_Insert)
        yield settle()
        check(not prop("natronSceneTransformPivotMode"), "Insert turns pivot-move mode off")
        moved_pivot = values(edit_pivot)
        edit_pivot.set(moved_pivot[0] + 0.5, moved_pivot[1], moved_pivot[2])
        yield from wait_scene("the change of Edit's pivot knob")
        # The knob change reaches the handle with the sync it causes, which may not have started yet.
        yield ("until", lambda: changed(origin(), moved), POLL_TIMEOUT_S)
        check(changed(origin(), moved), "the Edited pivot follows Edit's pivot knob (%r, %r)" % (origin(), moved))
        edit_pivot.set(moved_pivot[0], moved_pivot[1], moved_pivot[2])
        yield from wait_scene("the pivot knob put back")
        yield ("until", lambda: close(origin(), moved, 1e-3), POLL_TIMEOUT_S)
        check(close(origin(), moved, 1e-3), "and comes back with it (%r, %r)" % (origin(), moved))
        rotate_before = values(edit_rotate)
        for offset in (QPointF(0.0, 80.0), QPointF(80.0, 0.0)):
            check(drag_handle(v, ROTATE_X, offset), "the X ring is drawn")
            yield from wait_scene("the X ring drag")
            if changed(values(edit_rotate), rotate_before):
                break
        check(changed(values(edit_rotate), rotate_before), "a ring drag turns the box")
        check(close(origin(), moved, 1e-3), "about the moved pivot, which stays put (%r, %r)" % (origin(), moved))

        section("The handle menu")
        pixels = handles()
        if check(UNIFORM_SCALE in pixels, "the centre box is drawn"):
            state = {}
            open_popup(v, pixels[UNIFORM_SCALE], state)
            ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
            if check(ok, "a right-click on the handle opens a menu"):
                popup = QApplication.activePopupWidget()
                check(popup.objectName() == "sceneHandleMenu", "it is the handle menu (%r)" % (popup.objectName(),))
                texts = [a.text().replace("&", "") for a in popup.actions() if not a.isSeparator()]
                report("NOTE handle menu %r" % (texts,))
                for wanted in ("Space", "Pivot"):
                    check(wanted in texts, "the handle menu has a %s submenu" % wanted)
                names = [a.objectName() for a in popup.actions()]
                for wanted in ("pivotMode", "persistent", "detached", "handleBigger", "handleSmaller", "keyTransform"):
                    check(wanted in names, "the handle menu has %s" % wanted)
                yield ("sleep", SETTLE_MS)
                shot("m603-handle-menu.png")
                QTest.keyClick(popup, Qt.Key_Escape)
            ok = yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
            check(ok, "Esc closes the handle menu")

        section("Node handle tool: Space and Pivot on Edit's handle")
        app.clearSelection()
        app.selectNode(edit, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(graphs, "the node graph is on screen")
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        QApplication.processEvents()
        rotate_before = values(edit_rotate)
        pivot_before = values(edit_pivot)
        edit_rotate.set(0.0, 0.0, 90.0)
        edit_pivot.set(0.5, 0.0, 0.0)
        yield from wait_scene("Edit turned about Z with its pivot off centre")
        key(v, Qt.Key_Return)
        yield settle()
        node_handle = control("sceneToolBar", "sceneToolNodeHandle")
        if tool() != "nodeHandle" and node_handle is not None:
            node_handle.click()
        ok = yield ("until", lambda: tool() == "nodeHandle" and TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "the node handle tool draws Edit's handle (%r, %r)" % (tool(), sorted(handles())))
        choices = dict((name, view_action(name)) for name in ("world", "local", "parent", "selectionCentre", "currentPrim", "edited"))
        require(all(a is not None for a in choices.values()), "the view has every Space and Pivot action")
        check(all(a.isEnabled() for a in choices.values()), "every Space and Pivot entry is offered for an op's handle")

        def x_axis():
            f = frame()
            if len(f) != 12:
                return []
            length = math.sqrt(sum(c * c for c in f[3:6])) or 1.0
            return [c / length for c in f[3:6]]

        choices["edited"].trigger()
        choices["world"].trigger()
        ok = yield ("until", lambda: close(x_axis(), [1.0, 0.0, 0.0], 1e-3), POLL_TIMEOUT_S)
        check(ok, "in World Space the node handle's X arrow points along world X (%r)" % (x_axis(),))
        world_axis = x_axis()
        edited_origin = origin()
        choices["local"].trigger()
        ok = yield ("until", lambda: len(x_axis()) == 3 and changed(x_axis(), world_axis), POLL_TIMEOUT_S)
        local_axis = x_axis()
        report("NOTE node handle X arrow: world %r, local %r" % (world_axis, local_axis))
        check(ok and abs(sum(a * b for a, b in zip(local_axis, world_axis))) < 1e-3,
              "Local Space turns the node handle's arrows with Edit's 90 degree turn (%r)" % (local_axis,))
        translate_before = values(edit_translate)
        rotate_set = values(edit_rotate)
        for offset in (QPointF(80.0, 0.0), QPointF(0.0, -80.0)):
            check(drag_handle(v, TRANSLATE_X, offset), "the local X arrow is drawn")
            yield from wait_scene("the local X arrow drag")
            if changed(values(edit_translate), translate_before):
                break
        moved = [a - b for a, b in zip(values(edit_translate), translate_before)]
        report("NOTE local X arrow drag moved Edit's translate by %r" % (moved,))
        check(changed(moved, [0.0, 0.0, 0.0]) and not changed(values(edit_rotate), rotate_set),
              "a drag of the local X arrow moves Edit without turning it")
        check(abs(moved[0]) < 1e-3 * max(1.0, abs(moved[1])), "along the turned X axis, not along X (%r)" % (moved,))
        check(edit_undo(), "Edit > Undo is available after the local arrow drag")
        yield from wait_scene("the undo of the local arrow drag")
        check(close(values(edit_translate), translate_before, 1e-3), "one Undo puts Edit back")

        choices["selectionCentre"].trigger()
        ok = yield ("until", lambda: len(origin()) == 3 and changed(origin(), edited_origin), POLL_TIMEOUT_S)
        report("NOTE node handle origin: edited %r, selection centre %r" % (edited_origin, origin()))
        check(ok, "Selection Centre Pivot moves the node handle off Edit's own pivot")
        choices["edited"].trigger()
        ok = yield ("until", lambda: close(origin(), edited_origin, 1e-3), POLL_TIMEOUT_S)
        check(ok, "Edited Pivot puts it back on Edit's pivot (%r)" % (origin(),))

        choices["parent"].trigger()
        yield settle()
        translate_before = values(edit_translate)
        for offset in (QPointF(80.0, 0.0), QPointF(0.0, -80.0)):
            check(drag_handle(v, TRANSLATE_X, offset), "the X arrow is drawn in Parent Space")
            yield from wait_scene("the Parent Space arrow drag")
            if changed(values(edit_translate), translate_before):
                break
        check(changed(values(edit_translate)[0:1], translate_before[0:1]) and not changed(values(edit_translate)[1:], translate_before[1:]),
              "in Parent Space about Edit's pivot, the X arrow writes Edit's translate X alone (%r)" % (values(edit_translate),))
        check(edit_undo(), "Edit > Undo is available after the Parent Space drag")
        yield from wait_scene("the undo of the Parent Space drag")

        choices["world"].trigger()
        choices["selectionCentre"].trigger()
        edit_rotate.set(*rotate_before)
        edit_pivot.set(*pivot_before)
        key(v, Qt.Key_Escape)
        yield from wait_scene("Edit put back")

        navigation.setValue(original_navigation)
        handle_size.setValue(original_handle_size)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
