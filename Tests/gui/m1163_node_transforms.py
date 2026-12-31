"""The 3D view's moving tools on the nodes selected in the node graph.

Graph, all into USDMerge Merge, into Viewer1: USDCard Card (/Card), USDCamera Cam (/Cam), USDLight
Key (/Key), USDCube Box (/Box) under USDXformPrim Rig (/Rig, rotate Y 30), so its prim is /Rig/Box,
USDCamera FileCam (/FileCam) reading scene-camera-tracked.usda with Edit Transform off, and USDCube
Extent (/Extent) beyond the file camera. Cameras and lights have no extent for the view's framing to
include, so Extent stretches it over the file camera and Cam.

Checks:
  - For each of Card, Cam, Key and Box: with only that node selected and no prim picked, the
    Select tool draws no handles; each of Translate, Rotate, Scale and Transform draws handles, a
    drag of one of the tool's handles changes that node's knob and adds no node, and one
    Edit > Undo restores the knob exactly.
  - FileCam selected: no handles and a message naming Edit Transform; with Edit Transform on, a
    drag writes its translate and one Undo restores it.
  - Card and Key selected together: one drag writes both, and one Undo restores both.
  - The light picked in the view and Card selected: the drag writes Card, not Key.
  - The viewer3DTransformTarget preference at Always Edit Node with Card selected: the drag
    writes Card and adds no USDEditTransform.

Screenshot: m1163-card-handles.png (full window), the translate handles on the selected card.

Mouse events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh. The screenshot
and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if
every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
DRAG_PX = 100.0
RIG_ANGLE = 30.0
LIGHT = "/Key"
POLICY_ALWAYS_EDIT = 2
TRANSLATE_X = 0
ROTATE_RINGS = (3, 4, 5)
SCALE_X = 6
UNIFORM_SCALE = 12
TOOLS = (
    ("translate", "sceneToolTranslate", "translate"),
    ("rotate", "sceneToolRotate", "rotate"),
    ("scale", "sceneToolScale", "scale"),
    ("transform", "sceneToolTransform", "translate"),
)

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow, QWidget

    from guitest import (FIXTURES, check, class_name, finish, menu_of, plugin_problem, report, require, run, section,
                         shot, widgets_of)

    camera_path = os.path.join(FIXTURES, "scene-camera-tracked.usda")
    require(os.path.isfile(camera_path), "fixture exists: " + camera_path)

    settings = NatronEngine.natron.getSettings()
    policy = settings.getParam("viewer3DTransformTarget")
    require(policy is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_policy = policy.getValue()

    def make(plugin_id, name, prim, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        node.getParam("primPath").setValue(prim)
        return node

    card = make("USDCard", "Card", "/Card", 0, 0)
    card.getParam("translate").set(-3.0, 0.0, 0.0)
    cam = make("USDCamera", "Cam", "/Cam", 150, 0)
    cam.getParam("translate").set(0.0, 2.0, 4.0)
    key_light = make("USDLight", "Key", LIGHT, 300, 0)
    key_light.getParam("translate").set(3.0, 1.0, 0.0)
    box = make("USDCube", "Box", "/Box", 450, 0)
    box.getParam("translate").set(0.0, 0.0, -2.0)
    rig = make("USDXformPrim", "Rig", "/Rig", 450, 100)
    rig.getParam("rotate").set(0.0, RIG_ANGLE, 0.0)
    file_cam = make("USDCamera", "FileCam", "/FileCam", 600, 0)
    file_cam.getParam("file").setValue(camera_path)
    file_cam.getParam("readFromFile").setValue(True)
    file_cam.getParam("editTransform").setValue(False)
    extent = make("USDCube", "Extent", "/Extent", 750, 0)
    extent.getParam("translate").set(7.0, 2.5, 13.0)
    merge = app.createNode("USDMerge")
    require(merge is not None, "create USDMerge", plugin_problem("USDMerge"))
    merge.setScriptName("Merge")
    merge.setPosition(300, 250)
    require(rig.connectInput(0, box), "connect Box into Rig")
    for i, node in enumerate((card, cam, key_light, rig, file_cam, extent)):
        require(merge.connectInput(i, node), "connect %s into Merge" % node.getScriptName())
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 400)
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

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
        v = view()
        if v is not None and not v.property("natronSceneRecordGuides"):
            v.setProperty("natronSceneRecordGuides", True)
            v.update()
        value = prop("natronSceneGuides")
        return dict((str(e[0]), QPoint(int(round(float(e[2]))), int(round(float(e[3]))))) for e in value or [])

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def control(bar_name, name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        b = tabs[0].findChild(QWidget, bar_name)
        if b is None:
            return None
        # A child's wrapper lives only as long as its parent's.
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def click(v, pos):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return selection()

    def drag(v, start, offset):
        end = start + offset
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + offset * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def wait_scene():
        """Waits for the scene the last edit asked for, then for a paint of it."""
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        return ok

    def values(node, name):
        param = node.getParam(name)
        return [param.getValue(i) for i in range(3)]

    def node_count():
        return len(app.getChildren())

    def edit_nodes():
        return [n for n in app.getChildren() if n.getPluginID() == "USDEditTransform"]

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

    def choose_tool(tool, button):
        b = control("sceneToolBar", button)
        require(b is not None, "the scene tool bar has %s" % button)
        ok = yield ("until", lambda: b.isEnabled(), POLL_TIMEOUT_S)
        require(ok, "%s is enabled" % button)
        b.click()
        yield settle()
        require(prop("natronSceneTransformTool") == tool, "clicking %s picks the %s tool (%r)"
                % (button, tool, prop("natronSceneTransformTool")))

    def select_nodes(nodes):
        app.clearSelection()
        for node in nodes:
            app.selectNode(node, False)
        QApplication.processEvents()

    def clear_pick(v):
        yield from choose_tool("select", "sceneToolSelect")
        click(v, QPoint(4, 4))
        yield settle()

    def wait_handles():
        yield settle()
        ok = yield ("until", lambda: len(handles()) > 0, POLL_TIMEOUT_S)
        return ok

    def drag_tool(v, tool, node, knob):
        """Drags one of the tool's handles until node's knob changes; True when it did."""
        before = values(node, knob)
        pixels = handles()
        if tool == "rotate":
            attempts = [(pixels[r], QPointF(dx, dy)) for r in ROTATE_RINGS if r in pixels
                        for dx, dy in ((DRAG_PX, 0.0), (0.0, DRAG_PX))]
        elif tool == "scale":
            attempts = []
            if SCALE_X in pixels:
                origin = pixels.get(UNIFORM_SCALE)
                direction = (pixels[SCALE_X] - origin) if origin is not None else QPointF(1.0, 0.0)
                length = math.hypot(direction.x(), direction.y()) or 1.0
                attempts.append((pixels[SCALE_X], direction * (DRAG_PX / length)))
        else:
            attempts = [(pixels[TRANSLATE_X], QPointF(DRAG_PX, 0.0))] if TRANSLATE_X in pixels else []
        for start, offset in attempts:
            drag(v, start, offset)
            ok = yield ("until", lambda: values(node, knob) != before, 5.0)
            if ok:
                return True
            pixels = handles()
        return False

    def moves_by_tool(v, node):
        section(node.getScriptName())
        select_nodes([node])
        yield from clear_pick(v)
        yield settle()
        check(handles() == {}, "the Select tool draws no handles on selected %s" % node.getScriptName())
        for tool, button, knob in TOOLS:
            yield from choose_tool(tool, button)
            ok = yield from wait_handles()
            if not check(ok, "the %s tool draws handles on selected %s" % (tool, node.getScriptName())):
                continue
            if node is card and tool == "translate":
                shot("m1163-card-handles.png")
            before = values(node, knob)
            count = node_count()
            moved = yield from drag_tool(v, tool, node, knob)
            report("NOTE %s %s %r -> %r" % (node.getScriptName(), knob, before, values(node, knob)))
            check(moved, "a %s drag writes %s's %s" % (tool, node.getScriptName(), knob))
            check(node_count() == count and edit_nodes() == [], "and adds no node")
            if moved:
                check(edit_undo(), "Edit > Undo is enabled after the %s drag" % tool)
                check(values(node, knob) == before, "one Undo restores %s's %s exactly (%r)"
                      % (node.getScriptName(), knob, values(node, knob)))
            yield from wait_scene()

    def steps():
        require(viewer.connectInput(0, merge), "connect the Viewer to Merge")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        guides()
        v.activateWindow()
        v.setFocus()
        QTest.keyClick(v, Qt.Key_A)
        yield settle()

        for node in (card, cam, key_light, box):
            yield from moves_by_tool(v, node)

        section("file camera")
        select_nodes([file_cam])
        yield from clear_pick(v)
        yield from choose_tool("translate", "sceneToolTranslate")
        def message():
            return str(prop("natronSceneTransformMessage") or "")

        ok = yield ("until", lambda: "Edit Transform" in message(), POLL_TIMEOUT_S)
        check(ok, "with Edit Transform off the view says to turn it on (%r)" % (message(),))
        check(handles() == {}, "and draws no handles")
        file_cam.getParam("editTransform").setValue(True)
        yield from wait_scene()
        ok = yield from wait_handles()
        if check(ok, "with Edit Transform on the camera has handles"):
            before = values(file_cam, "translate")
            moved = yield from drag_tool(v, "translate", file_cam, "translate")
            check(moved, "and a drag writes its translate")
            if moved:
                check(edit_undo(), "Edit > Undo is enabled after the drag")
                check(values(file_cam, "translate") == before, "one Undo restores FileCam's translate")
        yield from wait_scene()

        section("two nodes")
        select_nodes([card, key_light])
        yield from clear_pick(v)
        yield from choose_tool("translate", "sceneToolTranslate")
        ok = yield from wait_handles()
        if check(ok, "two selected nodes have handles"):
            card_before = values(card, "translate")
            key_before = values(key_light, "translate")
            moved = yield from drag_tool(v, "translate", card, "translate")
            check(moved and values(key_light, "translate") != key_before, "one drag writes Card and Key")
            if moved:
                check(edit_undo(), "Edit > Undo is enabled after the drag")
                check(values(card, "translate") == card_before and values(key_light, "translate") == key_before,
                      "one Undo restores both")
        yield from wait_scene()

        section("node wins over a picked prim")
        app.clearSelection()
        yield from choose_tool("select", "sceneToolSelect")
        ok = yield ("until", lambda: LIGHT in guides(), POLL_TIMEOUT_S)
        check(ok, "the light's guide is drawn (%r)" % (sorted(guides()),))
        point = guides().get(LIGHT)
        require(point is not None and click(v, point) == [LIGHT], "a click on the light guide picks %s (got %r)"
                % (LIGHT, selection()))
        select_nodes([card])
        yield from choose_tool("translate", "sceneToolTranslate")
        ok = yield from wait_handles()
        if check(ok, "the selected card has handles while %s is picked" % LIGHT):
            key_before = values(key_light, "translate")
            moved = yield from drag_tool(v, "translate", card, "translate")
            check(moved, "the drag writes Card")
            check(values(key_light, "translate") == key_before, "and leaves the picked light's Key alone")
            if moved:
                check(edit_undo(), "Edit > Undo is enabled after the drag")
        yield from wait_scene()

        section("Always Edit Node")
        policy.setValue(POLICY_ALWAYS_EDIT)
        select_nodes([card])
        yield from clear_pick(v)
        yield from choose_tool("translate", "sceneToolTranslate")
        ok = yield from wait_handles()
        if check(ok, "the selected card has handles under Always Edit Node"):
            before = values(card, "translate")
            count = node_count()
            moved = yield from drag_tool(v, "translate", card, "translate")
            check(moved, "the drag writes Card")
            check(node_count() == count and edit_nodes() == [], "and adds no USDEditTransform")
            if moved:
                check(edit_undo(), "Edit > Undo is enabled after the drag")
                check(values(card, "translate") == before, "one Undo restores Card's translate")
        policy.setValue(original_policy)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
