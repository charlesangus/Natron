"""Where a drag of the scene view's transform widget writes after a double click targets a prim.

Graph: USDLight Key (Prim Path /Key, translate 3 1 0) into USDXformPrim Rig (Prim Path /Rig, rotate
Y 30), and USDRead(scene-reference.usda); both into USDMerge Merge, into Viewer1. The light is the
prim /Rig/Key, made by a node with translate knobs under a re-parenting transform; /World/Box comes
from a file and has no owner node. Each drag is the translate tool's X arrow dragged 100 px. Each
prim is targeted by a double click under the Select tool, after which T picks the translate tool.

Checks:
  - A single click on the light selects it and draws no handles.
  - Owner: a double click on the light targets it, selects Key in the node graph and opens its
    settings panel. Dragging writes Key's translate and adds no node; the change, in Rig's turned
    space, moves the light along world X (the local delta is 30 degrees off X); one Edit > Undo
    restores Key's translate exactly.
  - Unowned: a double click on the box targets it. Dragging inserts a USDEditTransform between
    Merge and the Viewer with pattern /World/Box, selects it and opens its settings panel; a second
    drag edits that node rather than adding another; Undo twice removes it and reconnects the
    Viewer to Merge.
  - Replace mode, behind a USDEditTransform Shadow (pattern /Rig/Key, between Merge and the
    Viewer, its translate the light's world position): it discards Key's transform, so a double
    click on the light selects and opens Shadow, and the drag writes Shadow's translate, leaves Key
    alone and adds no node; one Undo restores Shadow. With Shadow's translate zeroed, in Append
    mode a new double click selects Key again and the drag writes Key.

Screenshots: scene-target-owner.png, scene-target-edit-node.png, scene-target-replace.png (full
window), each with a _viewer.png crop of the scene view.

Mouse and key events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0
only if every check passed.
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
NUKE_PRESET = 0
RIG_ANGLE = 30.0
LIGHT = "/Rig/Key"
BOX = "/World/Box"
MODE_APPEND = 0
MODE_REPLACE = 1
TRANSLATE_X = 0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow

    from guitest import (FIXTURES, OUT, check, class_name, double_click, edit_target, finish, menu_of, plugin_problem,
                         report, require, run, shot, widgets_of)

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NUKE_PRESET)

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    key_light = make("USDLight", "Key", 0, 0)
    key_light.getParam("primPath").setValue("/Key")
    key_light.getParam("translate").set(3.0, 1.0, 0.0)
    rig = make("USDXformPrim", "Rig", 0, 100)
    rig.getParam("primPath").setValue("/Rig")
    rig.getParam("rotate").set(0.0, RIG_ANGLE, 0.0)
    usd = make("USDRead", "Read", 300, 100)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    merge = make("USDMerge", "Merge", 150, 200)
    require(rig.connectInput(0, key_light), "connect Key into Rig")
    require(merge.connectInput(0, rig), "connect Rig into Merge")
    require(merge.connectInput(1, usd), "connect Read into Merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 400)
    light_translate = key_light.getParam("translate")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def guides():
        v = view()
        value = v.property("natronSceneGuides") if v is not None else None
        return dict((str(e[0]), QPoint(int(round(float(e[2]))), int(round(float(e[3]))))) for e in value or [])

    def handles():
        v = view()
        value = v.property("natronSceneTransformHandles") if v is not None else None
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def mouse(v, kind, pos, button, buttons):
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)

    def click(v, pos):
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return selection()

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

    def values(param):
        return [param.getValue(i) for i in range(3)]

    def edit_nodes():
        return sorted((n for n in app.getChildren() if n.getPluginID() == "USDEditTransform"), key=lambda n: n.getScriptName())

    def viewer_input():
        node = viewer.getInput(0)
        return node.getScriptName() if node is not None else None

    def crop():
        v = view()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def save_shots(name):
        shot(name + ".png")
        image = crop()
        if image is not None:
            path = os.path.join(OUT, name + "_viewer.png")
            image.save(path)
            report("SHOT " + path)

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

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def wait_scene():
        """Waits for the scene the last edit asked for, then for a paint of it."""
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        return ok

    def drag_x(v):
        """Drags the X arrow 100 px to the right; False when the arrow is not drawn."""
        pixels = handles()
        if TRANSLATE_X not in pixels:
            return False
        start = pixels[TRANSLATE_X]
        end = start + QPointF(100.0, 0.0)
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return True

    def selected_nodes():
        return sorted(n.getScriptName() for n in app.getSelectedNodes())

    def target(v, point, path):
        """Double-clicks point under the Select tool, then picks the translate tool; True when the
        double click targets path alone. The target is cleared first, so a target left from an
        earlier step cannot pass for this one."""
        key(v, Qt.Key_Q)
        QMetaObject.invokeMethod(v, "clearEditTarget")
        QApplication.processEvents()
        double_click(v, point)
        ok = yield ("until", lambda: edit_target(view()) == [path], POLL_TIMEOUT_S)
        key(v, Qt.Key_T)
        yield settle()
        return ok

    def target_light(v):
        point = guides().get(LIGHT)
        if point is None:
            return False
        ok = yield from target(v, point, LIGHT)
        return ok

    def steps():
        require(viewer.connectInput(0, merge), "connect the Viewer to Merge")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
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
        box = min(on_box, key=lambda p: abs(p.x() - cx) + abs(p.y() - cy))

        # A single click only selects.
        app.clearSelection()
        light_point = guides().get(LIGHT)
        require(light_point is not None and click(v, light_point) == [LIGHT],
                "a click on the light guide selects %s (got %r)" % (LIGHT, selection()))
        key(v, Qt.Key_T)
        yield settle()
        check(handles() == {}, "a single click draws no handles under the translate tool (got %r)" % (handles(),))
        check(edit_target(v) == [] and selected_nodes() == [], "and targets nothing (%r, %r)" % (edit_target(v), selected_nodes()))

        # Owner: the light's own knobs.
        ok = yield from target_light(v)
        require(ok, "a double click on the light guide targets %s (got %r)" % (LIGHT, edit_target(view())))
        check(selected_nodes() == ["Key"], "and selects its owner Key in the node graph (got %r)" % (selected_nodes(),))
        ok = yield ("until", lambda: panel_of(key_light) is not None, POLL_TIMEOUT_S)
        check(ok, "and opens Key's settings panel")
        before = values(light_translate)
        require(drag_x(v), "the translate tool draws the X arrow on the light")
        after = values(light_translate)
        report("NOTE Key translate %r -> %r" % (before, after))
        moved = [a - b for a, b in zip(after, before)]
        check(math.hypot(moved[0], moved[2]) > 1e-3 and abs(moved[1]) < 1e-9, "the drag writes Key's translate")
        angle = math.degrees(math.atan2(moved[2], moved[0])) % 180.0
        check(abs(angle - RIG_ANGLE) < 0.5 or abs(angle - (180.0 - RIG_ANGLE)) < 0.5,
              "the change is in Rig's turned space, %g degrees off X (got %g)" % (RIG_ANGLE, angle))
        check(edit_nodes() == [] and viewer_input() == "Merge", "an owned prim adds no node")
        ok = yield from wait_scene()
        save_shots("scene-target-owner")
        check(edit_undo(), "Edit > Undo is enabled after the drag")
        check(values(light_translate) == before, "one Undo restores Key's translate exactly (%r)" % (values(light_translate),))
        ok = yield from wait_scene()

        # Unowned: a file's prim gets an edit node.
        app.clearSelection()
        ok = yield from target(v, box, BOX)
        require(ok, "a double click on the box targets it (got %r)" % (edit_target(view()),))
        check(selected_nodes() == [], "an unowned prim selects no node (got %r)" % (selected_nodes(),))
        require(drag_x(v), "the translate tool draws the X arrow on the box")
        created = edit_nodes()
        if check(len(created) == 1, "dragging the box creates one USDEditTransform (got %d)" % len(created)):
            node = created[0]
            check(node.getParam("primPattern").getValue() == BOX, "its pattern is the box (%r)" % (node.getParam("primPattern").getValue(),))
            check(abs(node.getParam("translate").getValue(0)) > 1e-3, "its translate moves the box")
            check(viewer_input() == node.getScriptName(), "the Viewer now shows it")
            source = node.getInput(0)
            check(source is not None and source.getScriptName() == "Merge", "it is inserted after Merge")
            check(node.getScriptName() in selected_nodes(), "it is selected (%r)" % (selected_nodes(),))
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
            check(ok, "the drag opens the created node's settings panel")
        ok = yield from wait_scene()
        save_shots("scene-target-edit-node")
        if len(created) == 1:
            first = created[0].getParam("translate").getValue(0)
            require(drag_x(v), "the X arrow is drawn on the box after the first drag")
            again = edit_nodes()
            check(len(again) == 1, "a second drag of the box edits the node the first created (%d nodes)" % len(again))
            check(abs(created[0].getParam("translate").getValue(0) - first) > 1e-3, "and moves it further")
            check(edit_undo(), "Edit > Undo undoes the second drag")
            check(abs(created[0].getParam("translate").getValue(0) - first) < 1e-9, "which restores the first drag's value")
            ok = yield from wait_scene()
        check(edit_undo(), "Edit > Undo is enabled after the drag")
        ok = yield ("until", lambda: edit_nodes() == [], POLL_TIMEOUT_S)
        check(ok, "one Undo removes the created node")
        check(viewer_input() == "Merge", "and reconnects the Viewer to Merge (got %r)" % (viewer_input(),))
        ok = yield from wait_scene()

        # A Replace-mode USDEditTransform matching the light shadows Key.
        shadow = make("USDEditTransform", "Shadow", 150, 300)
        app.clearSelection()
        shadow.getParam("primPattern").setValue(LIGHT)
        shadow.getParam("mode").setValue(MODE_REPLACE)
        # Replace mode drops Rig's turn and Key's translate, so with no translate of its own Shadow
        # would put the light at the origin, inside the box, whose faces hide its guide from a
        # click. Shadow places it where Key and Rig did.
        key_at = values(light_translate)
        turn = math.radians(RIG_ANGLE)
        shadow.getParam("translate").set(key_at[0] * math.cos(turn) + key_at[2] * math.sin(turn), key_at[1],
                                         key_at[2] * math.cos(turn) - key_at[0] * math.sin(turn))
        require(shadow.connectInput(0, merge), "connect Merge into Shadow")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, shadow), "connect Shadow into the Viewer")
        ok = yield from wait_scene()
        ok = yield from target_light(v)
        require(ok, "a double click on the light guide targets %s behind Shadow (got %r)" % (LIGHT, edit_target(view())))
        check(selected_nodes() == ["Shadow"], "and selects Shadow, which owns it in Replace mode (got %r)" % (selected_nodes(),))
        ok = yield ("until", lambda: panel_of(shadow) is not None, POLL_TIMEOUT_S)
        check(ok, "and opens Shadow's settings panel")
        before = values(light_translate)
        shadow_translate = shadow.getParam("translate")
        shadow_before = values(shadow_translate)
        require(drag_x(v), "the X arrow is drawn on the light behind Shadow")
        report("NOTE Shadow translate %r -> %r" % (shadow_before, values(shadow_translate)))
        check(values(shadow_translate) != shadow_before, "a Replace-mode USDEditTransform matching the light takes the drag")
        check(values(light_translate) == before, "and Key, whose transform it discards, is left alone")
        check([n.getScriptName() for n in edit_nodes()] == ["Shadow"], "and no node is added")
        ok = yield from wait_scene()
        save_shots("scene-target-replace")
        check(edit_undo(), "Edit > Undo is enabled after the drag")
        check(values(shadow_translate) == shadow_before, "one Undo restores Shadow's translate exactly")
        ok = yield from wait_scene()
        shadow.getParam("translate").set(0.0, 0.0, 0.0)
        shadow_before = values(shadow_translate)
        shadow.getParam("mode").setValue(MODE_APPEND)
        app.clearSelection()
        ok = yield from wait_scene()
        ok = yield from target_light(v)
        require(ok, "a double click on the light guide targets %s in Append mode" % LIGHT)
        check(selected_nodes() == ["Key"], "and selects Key, which Shadow no longer shadows (got %r)" % (selected_nodes(),))
        require(drag_x(v), "the X arrow is drawn on the light in Append mode")
        check(values(light_translate) != before and values(shadow_translate) == shadow_before,
              "an Append-mode USDEditTransform does not shadow Key, which takes the drag")
        check(edit_undo(), "Edit > Undo undoes the Append-mode drag")
        check(values(light_translate) == before, "which restores Key's translate exactly")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
