"""Geometry node handles in the 3D view: GeoTransform's translate arrows, rotate rings and scale
boxes under each transform target, a GeoTransform made by Always Edit, GeoPrimitive's size boxes
and GeoUVProject's projection frame with the node handle tool. Always Edit on a disabled viewed
GeoTransform makes a new one, and picked GeoEdit components show no Nothing to move message.

Graph: GeoPrimitive Cube (cube) into GeoTransform Xform into GeoUVProject UV, with Viewer1 on
Xform. Handles are read from natronSceneTransformHandles (handle, x, y; handle = kind * 3 + axis,
kind 0 translate, 1 rotate, 2 scale, 3 plane, and 12 the centre box) and the frame from
natronSceneTransformFrame (origin, then X, Y and Z axes).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
MAYA_PRESET = 1
OWNER = 0
OPEN_EDIT = 1
ALWAYS_EDIT = 2
CUBE = 2
TRANSLATE_X = 0
ROTATE_X = 3
SCALE_X = 6
UNIFORM_SCALE = 12
COMBINED_KINDS = [0, 1, 2, 3, 4]

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    import guitest as gt
    from guitest import check, class_name, finish, menu_of, plugin_problem, report, require, run, section, shot, widgets_of

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    transform_target = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(transform_target is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_target = transform_target.getValue()
    navigation.setValue(MAYA_PRESET)
    transform_target.setValue(OWNER)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    xform = make("GeoTransform", "Xform", 0, 120)
    require(xform.connectInput(0, cube), "connect Cube into Xform")
    uv = make("GeoUVProject", "UV", 0, 240)
    require(uv.connectInput(0, xform), "connect Xform into UV")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)
    translate = xform.getParam("translate")
    rotate = xform.getParam("rotate")
    scale = xform.getParam("scale")
    group = xform.getParam("group")
    cube_size = cube.getParam("cubeSize")
    uv_translate = uv.getParam("translate")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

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

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def origin():
        value = prop("natronSceneTransformFrame")
        f = [float(x) for x in value] if value else []
        return f[0:3] if len(f) == 12 else []

    def tool():
        return str(prop("natronSceneTransformTool"))

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def drag_handle(v, handle, offset, steps=10):
        pixels = handles()
        if handle not in pixels:
            return False
        start = pixels[handle]
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + offset * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + offset, Qt.LeftButton, Qt.NoButton)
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

    def changed(a, b):
        return any(abs(x - y) > 1e-4 for x, y in zip(a, b))

    def only_x_changed(after, before):
        return changed(after[0:1], before[0:1]) and not changed(after[1:], before[1:])

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

    def view_input(node, label):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + label)

    def open_panel(node):
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(node, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(graphs, "the node graph is on screen")
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def geo_transforms():
        return [n for n in app.getChildren() if n.getPluginID() == "GeoTransform"]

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

    def steps():
        require(viewer.connectInput(0, xform), "connect the Viewer to Xform")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the geometry (%r)" % (prop("natronSceneError"),))
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        gt.close_all_panels()

        section("Owner: the GeoTransform upstream")
        transform_target.setValue(OWNER)
        pick_tool("sceneToolTranslate", "Translate")
        yield settle()
        check(tool() == "translate", "the Translate button picks the translate tool (got %r)" % (tool(),))
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "the translate tool draws Xform's arrows with nothing selected (%r)" % (sorted(handles()),))
        before = values(translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(80.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the X arrow drag")
        after = values(translate)
        report("NOTE translate %r -> %r" % (before, after))
        check(only_x_changed(after, before), "a drag of the X arrow changes Xform's translate along X only")
        moved = origin()
        check(len(moved) == 3 and abs(moved[0] - after[0]) < 1e-3, "the frame sits at the pivot carried by translate (%r)" % (moved,))
        shot("m604-geotransform-handle.png")

        pick_tool("sceneToolRotate", "Rotate")
        yield settle()
        before = values(rotate)
        for offset in (QPointF(0.0, 80.0), QPointF(80.0, 0.0)):
            check(drag_handle(v, ROTATE_X, offset), "the X ring is drawn")
            yield from wait_scene("the X ring drag")
            if changed(values(rotate), before):
                break
        check(only_x_changed(values(rotate), before), "a drag of the X ring changes Xform's rotate about X only (%r)" % (values(rotate),))

        pick_tool("sceneToolScale", "Scale")
        yield settle()
        before = values(scale)
        for offset in (QPointF(80.0, 0.0), QPointF(0.0, -80.0)):
            check(drag_handle(v, SCALE_X, offset), "the X box is drawn")
            yield from wait_scene("the X box drag")
            if changed(values(scale), before):
                break
        check(changed(values(scale), before), "a drag of the X box changes Xform's scale (%r)" % (values(scale),))

        pick_tool("sceneToolTransform", "Transform")
        yield settle()
        kinds = sorted(set(min(h // 3, 4) for h in handles()))
        check(kinds == COMBINED_KINDS, "the transform tool draws every kind of part on Xform (kinds %r)" % (kinds,))

        group.setValue("0")
        yield from wait_scene("Xform's group set")
        ok = yield ("until", lambda: not handles(), POLL_TIMEOUT_S)
        check(ok, "with no GeoTransform moving the whole geometry, Owner draws no handle (%r)" % (sorted(handles()),))
        check("Nothing to move" in str(prop("natronSceneTransformMessage") or ""),
              "and says why (%r)" % (prop("natronSceneTransformMessage"),))
        group.setValue("")
        yield from wait_scene("Xform's group cleared")
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "clearing the group brings Xform's handle back")

        section("Open Edit: the node whose panel is open")
        transform_target.setValue(OPEN_EDIT)
        gt.close_all_panels()
        yield settle()
        ok = yield ("until", lambda: not handles(), POLL_TIMEOUT_S)
        check(ok, "with no panel open, Open Edit draws no handle (%r)" % (sorted(handles()),))
        open_panel(xform)
        yield settle()
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "opening Xform's panel draws its handle")
        before = values(translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(-60.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the Open Edit drag")
        check(only_x_changed(values(translate), before), "the drag moves Xform along X (%r)" % (values(translate),))
        gt.close_all_panels()

        section("Always Edit: a GeoTransform made on release")
        transform_target.setValue(ALWAYS_EDIT)
        view_input(cube, "Cube")
        yield from wait_scene("viewing Cube")
        pick_tool("sceneToolTranslate", "Translate")
        yield settle()
        count = len(geo_transforms())
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "Always Edit draws a handle on Cube's geometry")
        check(drag_handle(v, TRANSLATE_X, QPointF(80.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the Always Edit drag")
        made = [n for n in geo_transforms() if n.getScriptName() != "Xform"]
        check(len(geo_transforms()) == count + 1 and len(made) == 1, "the drag makes one GeoTransform (%d -> %d)" % (count, len(geo_transforms())))
        if made:
            new_translate = values(made[0].getParam("translate"))
            check(changed(new_translate[0:1], [0.0]) and not changed(new_translate[1:], [0.0, 0.0]),
                  "which holds the move along X (%r)" % (new_translate,))
            check(made[0].getInput(0) is not None and made[0].getInput(0).getScriptName() == "Cube", "after Cube")
        check(edit_undo(), "Edit > Undo is enabled")
        yield from wait_scene("the undo")
        check(len(geo_transforms()) == count, "undo takes the made GeoTransform away (%d)" % (len(geo_transforms()),))

        section("Node handle tool: GeoPrimitive's size and GeoUVProject's projection")
        transform_target.setValue(OWNER)
        open_panel(cube)
        yield settle()
        node_handle = control("sceneToolBar", "sceneToolNodeHandle")
        ok = yield ("until", lambda: node_handle is not None and node_handle.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "Cube's open panel enables the node handle tool")
        if node_handle is not None:
            node_handle.click()
        yield settle()
        check(tool() == "nodeHandle", "the node handle tool is picked (got %r)" % (tool(),))
        ok = yield ("until", lambda: SCALE_X in handles(), POLL_TIMEOUT_S)
        check(ok and TRANSLATE_X not in handles() and ROTATE_X not in handles(),
              "Cube offers size boxes only (%r)" % (sorted(handles()),))
        before = values(cube_size)
        for offset in (QPointF(80.0, 0.0), QPointF(0.0, -80.0)):
            check(drag_handle(v, SCALE_X, offset), "the X size box is drawn")
            yield from wait_scene("the size box drag")
            if changed(values(cube_size), before):
                break
        check(only_x_changed(values(cube_size), before), "a drag of the X box sizes the cube along X (%r)" % (values(cube_size),))

        view_input(uv, "UV")
        yield from wait_scene("viewing UV")
        open_panel(uv)
        yield settle()
        ok = yield ("until", lambda: node_handle is not None and node_handle.isEnabled(), POLL_TIMEOUT_S)
        check(ok, "UV's open panel enables the node handle tool")
        if node_handle is not None and tool() != "nodeHandle":
            node_handle.click()
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "UV draws its projection frame")
        shot("m604-uvproject-frame.png")
        before = values(uv_translate)
        check(drag_handle(v, TRANSLATE_X, QPointF(60.0, 0.0)), "the projection's X arrow is drawn")
        yield from wait_scene("the projection drag")
        check(only_x_changed(values(uv_translate), before), "a drag moves UV's projection along X (%r)" % (values(uv_translate),))

        section("Always Edit: a disabled viewed GeoTransform is not reused")
        gt.close_all_panels()
        transform_target.setValue(ALWAYS_EDIT)
        view_input(xform, "Xform")
        yield from wait_scene("viewing Xform")
        xform.getParam("disableNode").setValue(True)
        yield from wait_scene("disabling Xform")
        pick_tool("sceneToolTranslate", "Translate")
        yield settle()
        count = len(geo_transforms())
        before = values(translate)
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "Always Edit draws a handle on the disabled Xform's geometry")
        check(drag_handle(v, TRANSLATE_X, QPointF(80.0, 0.0)), "the X arrow is drawn")
        yield from wait_scene("the drag on the disabled Xform")
        made = [n for n in geo_transforms() if n.getScriptName() != "Xform"]
        check(len(geo_transforms()) == count + 1 and len(made) == 1,
              "the drag makes a new GeoTransform instead of editing the disabled Xform (%d -> %d)" % (count, len(geo_transforms())))
        check(not changed(values(translate), before), "the disabled Xform's translate is left alone (%r)" % (values(translate),))
        if made:
            check(made[0].getInput(0) is not None and made[0].getInput(0).getScriptName() == "Xform", "the new one comes after Xform")
        check(edit_undo(), "Edit > Undo is enabled")
        yield from wait_scene("the undo")
        check(len(geo_transforms()) == count, "undo takes the made GeoTransform away (%d)" % (len(geo_transforms()),))
        xform.getParam("disableNode").setValue(False)
        yield from wait_scene("enabling Xform")

        section("Owner: picked GeoEdit components drag without a Nothing to move message")
        transform_target.setValue(OWNER)
        edit = make("GeoEdit", "Edit", 200, 120)
        require(edit.connectInput(0, cube), "connect Cube into Edit")
        view_input(edit, "Edit")
        yield from wait_scene("viewing Edit")
        pick_tool("sceneToolSelect", "Select")
        pick_tool("geoPickPoints", "Points")
        yield settle()
        v = view()
        v.setProperty("natronSceneTransformMessage", "")
        start, end = QPointF(3.0, 3.0), QPointF(v.width() - 4.0, v.height() - 4.0)
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        ok = yield ("until", lambda: int(prop("natronGeoSelectionCount") or 0) > 0, POLL_TIMEOUT_S)
        check(ok, "a marquee over the view picks Edit's points")
        pick_tool("sceneToolTranslate", "Translate")
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        check(ok, "the picked points get their own handle (%r)" % (sorted(handles()),))
        yield settle()
        yield settle()
        message = str(prop("natronSceneTransformMessage") or "")
        check("Nothing to move" not in message, "no Nothing to move message while the points' handle is up (%r)" % (message,))
        pick_tool("geoPickObjects", "Objects")

        gt.close_all_panels()
        navigation.setValue(original_navigation)
        transform_target.setValue(original_target)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
