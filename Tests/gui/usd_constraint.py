"""USDConstraint aims a USDCamera at an animated USDSphere, and its panel follows the Type knob.

Graph: USDCamera1 (at (0, 0, 10)) and USDSphere1 into USDXformPrim "Ball" (translate keyed from
(-3, 0, 0) at frame 1 to (3, 2, -2) at frame 10), both into USDMerge1, into USDConstraint1 (Type
Aim, Prim Pattern the camera's path, Target Prim the sphere's path), into Viewer1. The composed
stage is read by flattening the constraint to a .usda through a probe USDWrite and opening it with
pxr.

Checks:
 1. the Aim camera's world matrix differs between frames 1, 5 and 10, and at each its -Z axis points
    at the sphere's world position;
 2. Type Parent shows Position, Rotation, Scale and Shear and hides Look At Axis and Path Position;
    Type Aim shows Look At Axis and hides the four and Path Position; Type Follow Path shows Path
    Position and Look At Axis and hides the four;
 3. picking Type in the panel resets Maintain Offset to the new Type's default in the same undo
    step: with Maintain Offset on, Parent to Follow Path turns it off and one Edit > Undo puts back
    both Type and Maintain Offset; with it off, Parent to Follow Path leaves it off and Edit > Undo
    puts back Type without turning Maintain Offset on;
 4. the scene view looks through the aimed camera without error, and its drawn view
    (natronSceneDrawnView) puts the ball's origin at the centre of the view at frame 5.

Screenshots: usd_constraint_aim.png, usd_constraint_parent.png and usd_constraint_follow_path.png
(full window, the node's panel open) and usd_constraint_viewer.png (the scene view alone, looking
through the camera at frame 5).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

import shiboken6

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
FRAMES = (1, 5, 10)
BALL_FIRST = (-3.0, 0.0, 0.0)
BALL_LAST = (3.0, 2.0, -2.0)
CAMERA_AT = (0.0, 0.0, 10.0)
AIM_TOLERANCE = 1e-4
CENTRE_TOLERANCE = 0.02

TYPE_PARENT, TYPE_AIM, TYPE_FOLLOW_PATH = 0, 1, 2
PARENT_ONLY = ("position", "rotation", "scale", "shear")

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QWidget
    from pxr import Usd, UsdGeom

    import guitest
    from guitest import OUT, check, class_name, finish, menu_of, plugin_problem, report, require, run, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    camera = make("USDCamera", 0, 0)
    camera.getParam("translate").set(*CAMERA_AT)
    sphere = make("USDSphere", 250, 0)
    ball = make("USDXformPrim", 250, 100)
    ball.setScriptName("Ball")
    require(ball.connectInput(0, sphere), "connect the sphere into its USDXformPrim")
    translate = ball.getParam("translate")
    require(translate is not None, "USDXformPrim has a translate knob")
    for dim in range(3):
        translate.setValueAtTime(BALL_FIRST[dim], FRAMES[0], dim)
        translate.setValueAtTime(BALL_LAST[dim], FRAMES[-1], dim)
    merge = make("USDMerge", 120, 200)
    require(merge.connectInput(0, camera), "connect the camera into the merge")
    require(merge.connectInput(1, ball), "connect the ball into the merge")
    constraint = make("USDConstraint", 120, 300)
    require(constraint.connectInput(0, merge), "connect the merge into the constraint")
    camera_path = camera.getParam("primPath").getValue()
    ball_path = "/Ball/" + sphere.getScriptName()
    constraint.getParam("type").setValue(TYPE_AIM)
    constraint.getParam("primPattern").setValue(camera_path)
    constraint.getParam("targetPrim").setValue(ball_path)
    report("NOTE camera %r, ball %r" % (camera_path, ball_path))

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(120, 420)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 450, 300)
    counter = [0]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def read_stage(source, frame):
        """Flattens source at frame to a fresh .usda and opens it with pxr."""
        counter[0] += 1
        path = os.path.join(work_dir, "constraint%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(2)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def world_matrix(stage, path, frame):
        prim = stage.GetPrimAtPath(path)
        if not prim:
            return None
        return UsdGeom.Xformable(prim).ComputeLocalToWorldTransform(Usd.TimeCode(frame))

    def normalised(v):
        length = math.sqrt(sum(c * c for c in v))
        return tuple(c / length for c in v)

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    def visible(name):
        return constraint.getParam(name).getIsVisible()

    def check_visibility(label, shown, hidden):
        for name in shown:
            check(visible(name), "%s shows %s" % (label, name))
        for name in hidden:
            check(not visible(name), "%s hides %s" % (label, name))

    def open_menu(v):
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre),
                                                        Qt.NoModifier))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def find_action(menu, text):
        for a in menu.actions():
            if a.text().replace("&", "") == text:
                return a
            sub = menu_of(a)
            if sub is not None:
                found = find_action(sub, text)
                if found is not None:
                    return found
        return None

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def look_through(action_text):
        state = open_menu(view())
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        require(ok, "the scene view's context menu opens")
        action = find_action(QApplication.activePopupWidget(), action_text)
        check(action is not None and action.isEnabled(), "the context menu has an enabled %r" % action_text)
        if action is not None:
            action.trigger()
            QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

    py_viewer_holder = []
    # Holds the panel wrapper too: child wrappers die with their parent wrapper.
    combo_holder = []

    def combo_gone(w):
        return not shiboken6.isValid(w)

    def type_combo():
        """The Type ComboBox of the constraint's open panel, found by its entries."""
        del combo_holder[:]
        panel = panel_of(constraint)
        if panel is None or combo_gone(panel):
            return None, []
        for w in panel.findChildren(QWidget):
            try:
                if combo_gone(w) or class_name(w) != "ComboBox" or not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
            except RuntimeError:
                continue
            if "Parent" in items and "Aim" in items and "Follow Path" in items:
                combo_holder.extend([panel, w])
                return w, items
        return None, []

    def type_shown():
        combo, _ = type_combo()
        shown = str(combo.property("natronCurrentText") or "").strip() if combo is not None else None
        del combo_holder[:]
        return shown

    def pick_type(label):
        """Picks label in the Type menu as a user would, so the edit goes through the undo stack."""
        combo, items = type_combo()
        require(combo is not None, "the panel has the Type menu")
        require(label in items, "the Type menu lists %r" % label, repr(items))
        del combo, combo_holder[:]
        state = {}

        def press():
            # The press runs the menu's own exec() loop, so it must not run inside this generator.
            target, _ = type_combo()
            try:
                if target is not None:
                    centre = QPointF(target.rect().center())
                    event = QMouseEvent(QEvent.MouseButtonPress, centre, QPointF(target.mapToGlobal(centre)),
                                        Qt.LeftButton, Qt.LeftButton, Qt.NoModifier)
                    QApplication.sendEvent(target, event)
            except RuntimeError:
                # The pick can rebuild the panel, destroying the combo before exec() returns.
                if target is None or not combo_gone(target):
                    raise
            del combo_holder[:]
            state["closed"] = True

        QTimer.singleShot(0, press)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not ok:
            yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        require(ok, "the Type menu opens on a click")
        popup = QApplication.activePopupWidget()
        action = find_action(popup, label)
        enabled = action is not None and action.isEnabled()
        if enabled:
            # Return on the active entry goes through QMenu's own activation, which is what makes
            # exec() hand the entry back to the combo; QAction.trigger() leaves exec() returning nothing.
            popup.setActiveAction(action)
            QTest.keyClick(popup, Qt.Key_Return)
        del popup, action
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        require(enabled, "the Type menu has an enabled %r" % label)
        QApplication.processEvents()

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

    def undo_once():
        undo = edit_menu_action("undo")
        if not check(undo is not None and undo.isEnabled(), "Edit > Undo is enabled after picking Type"):
            return False
        undo.trigger()
        QApplication.processEvents()
        return True

    def check_type_undo(offset_before, offset_after):
        maintain = constraint.getParam("maintainOffset")
        type_param = constraint.getParam("type")
        type_param.setValue(TYPE_PARENT)
        maintain.setValue(offset_before)
        ok = yield ("until", lambda: type_shown() == "Parent", POLL_TIMEOUT_S)
        check(ok, "the Type menu shows Parent before the pick (%r)" % type_shown())
        yield from pick_type("Follow Path")
        yield ("sleep", SETTLE_MS)
        check(type_param.getValue() == TYPE_FOLLOW_PATH, "picking Follow Path sets Type (%r)" % type_param.getValue())
        check(maintain.getValue() == offset_after,
              "Parent to Follow Path with Maintain Offset %r leaves it %r (%r)" % (offset_before, offset_after, maintain.getValue()))
        if undo_once():
            yield ("sleep", SETTLE_MS)
            check(type_param.getValue() == TYPE_PARENT, "one undo puts Type back to Parent (%r)" % type_param.getValue())
            check(maintain.getValue() == offset_before,
                  "one undo puts Maintain Offset back to %r (%r)" % (offset_before, maintain.getValue()))

    def steps():
        # Aim through the frames.
        matrices = []
        ball_world = {}
        for frame in FRAMES:
            stage = read_stage(constraint, frame)
            require(stage is not None, "the constraint flattens to a stage at frame %d" % frame)
            cam = world_matrix(stage, camera_path, frame)
            target = world_matrix(stage, ball_path, frame)
            require(cam is not None and target is not None, "frame %d has the camera and the ball" % frame)
            position = tuple(cam.ExtractTranslation())
            ball_at = tuple(target.ExtractTranslation())
            ball_world[frame] = ball_at
            wanted = normalised(tuple(ball_at[i] - position[i] for i in range(3)))
            forward = normalised(tuple(-cam.GetRow3(2)[i] for i in range(3)))
            check(all(abs(forward[i] - wanted[i]) < AIM_TOLERANCE for i in range(3)),
                  "frame %d: the camera's -Z axis %r points at the ball %r" % (frame, forward, wanted))
            check(all(abs(position[i] - CAMERA_AT[i]) < AIM_TOLERANCE for i in range(3)),
                  "frame %d: the aimed camera keeps its position %r" % (frame, position))
            matrices.append(cam)
        check(matrices[0] != matrices[1] and matrices[1] != matrices[2],
              "the camera's world matrix changes from frame to frame")

        # The panel and its Type-dependent knobs.
        require(viewer.connectInput(0, constraint), "connect the Viewer to the constraint")
        yield from open_panel(constraint)
        yield ("sleep", SETTLE_MS)

        check_visibility("Type Aim", ("lookAtAxis",), PARENT_ONLY + ("pathPosition",))
        shot("usd_constraint_aim.png")

        constraint.getParam("type").setValue(TYPE_PARENT)
        yield ("sleep", SETTLE_MS)
        check_visibility("Type Parent", PARENT_ONLY, ("lookAtAxis", "pathPosition"))
        shot("usd_constraint_parent.png")

        constraint.getParam("type").setValue(TYPE_FOLLOW_PATH)
        yield ("sleep", SETTLE_MS)
        check_visibility("Type Follow Path", ("pathPosition", "lookAtAxis"), PARENT_ONLY)
        shot("usd_constraint_follow_path.png")

        # Type edits and their undo.
        yield from check_type_undo(True, False)
        yield from check_type_undo(False, False)

        # Looking through the aimed camera.
        constraint.getParam("type").setValue(TYPE_AIM)
        yield ("sleep", SETTLE_MS)
        guitest.close_all_panels()
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python wrapper")
        py_viewer_holder.append(py_viewer)
        py_viewer.seek(FRAMES[1])
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the aimed camera's scene (%r)" % (v.property("natronSceneError") if v else None,))
        yield from look_through(camera_path)
        ok = yield ("until", lambda: str(view().property("natronSceneLookThrough") or "") == camera_path, POLL_TIMEOUT_S)
        check(ok, "the view looks through %s (%r)" % (camera_path, view().property("natronSceneLookThrough")))
        yield ("sleep", SETTLE_MS)
        view().update()
        yield ("sleep", SETTLE_MS)
        v = view()
        check(not v.property("natronSceneError"), "the view through the camera has no error")
        drawn = [float(x) for x in (v.property("natronSceneDrawnView") or [])]
        if check(len(drawn) == 19, "the scene view reports its drawn view (%d values)" % len(drawn)):
            p = ball_world[FRAMES[1]] + (1.0,)
            clip = [sum(p[r] * drawn[r * 4 + c] for r in range(4)) for c in range(4)]
            centred = clip[3] > 0.0 and abs(clip[0] / clip[3]) < CENTRE_TOLERANCE and abs(clip[1] / clip[3]) < CENTRE_TOLERANCE
            check(centred, "the view through the aimed camera centres the ball (clip %r)" % (clip,))
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        path = os.path.join(OUT, "usd_constraint_viewer.png")
        image.copy(top_left.x(), top_left.y(), v.width(), v.height()).save(path)
        report("SHOT " + path)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
