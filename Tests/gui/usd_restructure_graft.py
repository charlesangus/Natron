"""USDRestructure and USDGraft in the GUI: the viewer and the transform handle follow moved prims
upstream, Graft's rows add and remove from the panel, and both panels for sign-off.

Graph: USDCamera ShotCam (Prim Path /ShotCam, at (0, 0, 10)) and USDCard Card (Prim Path /Card)
into USDXformPrim CardRig (Prim Path /CardRig), both into USDMerge Merge, into USDRestructure
RenameCam (Rename /ShotCam, Old Name Shot*, New Name Hero*, so /HeroCam), into USDRestructure
MoveCard (Reparent /CardRig under /Set, so /Set/CardRig/Card). USDSphere Ball (/ball), USDCube Box
(/box) and USDSphere Pebble (/pebble) merged make the Source scene of USDGraft Graft, whose Main is
MoveCard. A probe USDWrite flattens a node's scene to a .usda read back with pxr.

Sections, at 1920x1080:
 1. Rename camera: the flattened scene has /HeroCam and no active /ShotCam; the scene view's Look
    Through menu lists /HeroCam and not /ShotCam; picking it looks through /HeroCam with the scene
    drawn; Ctrl+L locks the view to it and a Ctrl+left drag (tumble) writes ShotCam's knobs, found
    upstream through RenameCam, and none of RenameCam's; one Undo restores ShotCam.
 2. Reparent: the flattened scene has /Set/CardRig/Card and no active /CardRig; with /Set/CardRig
    selected, the translate tool's X arrow dragged 100 px writes CardRig's translate and leaves
    MoveCard's, RenameCam's and Card's transform knobs alone, adding no node; one Undo restores it.
 3. Graft rows: row 1 filled, Add After on row 1 twice (the second insert pushes the first one's
    values down to row 3) and row 2 filled give three rows of distinct values; the flattened scene
    has all three grafts. Remove on row 2 leaves two rows holding the first and third rows' values,
    no row 3, and the flattened scene loses the middle graft only.
 4. Screenshots: Operation picked in the open USDRestructure panel's menu, as a user would, shows
    each operation's knobs and hides the others', then the USDGraft panel with its rows.

Screenshots, one file each: usd_restructure_reparent.png, usd_restructure_rename.png,
usd_restructure_duplicate.png, usd_restructure_remove_arcs.png and usd_graft_rows.png (full window,
the node's panel open).

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

import shiboken6

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
# The viewer3DNavigation preset in which a Ctrl+left drag tumbles.
CTRL_TUMBLE_PRESET = 0
POLICY_OWNER = 0
TRANSLATE_X = 0
CAMERA_AT = (0.0, 0.0, 10.0)
OLD_CAMERA = "/ShotCam"
NEW_CAMERA = "/HeroCam"
RIG = "/CardRig"
NEW_PARENT = "/Set"
MOVED_RIG = "/Set/CardRig"
MOVED_CARD = "/Set/CardRig/Card"
GRAFT_ROOT = "/Grafts"
OPERATION_REPARENT, OPERATION_RENAME, OPERATION_DUPLICATE, OPERATION_REMOVE_ARCS = 0, 1, 2, 3
NO_CAMERA_NODE = "has no Camera node to move"

ROW_STEMS = ("enable", "sourcePath", "destinationPath", "keepPosition", "keepMaterial")
ROW_A = (True, "/ball", "a", False, False)
ROW_B = (True, "/box", "b", True, False)
ROW_C = (True, "/pebble", "c", False, True)
ROW_DEFAULTS = (True, "", "", False, False)
GRAFT_A = GRAFT_ROOT + "/a/ball"
GRAFT_B = GRAFT_ROOT + "/b/box"
GRAFT_C = GRAFT_ROOT + "/c/pebble"

OPERATIONS = ("Reparent", "Rename", "Duplicate", "Remove Arcs")
OPERATION_KNOBS = {
    "Reparent": (("newParent", "createParents", "parentType", "parentSpecifier", "onlyDefineMissing", "method",
                  "invalidRelocate"),
                 ("oldName", "newName", "sourceMode", "totalNumber", "duplicateName", "removeReferences")),
    "Rename": (("oldName", "newName", "method", "invalidRelocate"),
               ("newParent", "createParents", "sourceMode", "totalNumber", "removeReferences")),
    "Duplicate": (("sourceMode", "totalNumber", "duplicateName", "separateDestination", "destination", "parentKind",
                   "referenceType", "instanceable", "pivot", "cumulative", "createParents"),
                  ("newParent", "oldName", "newName", "method", "removeReferences")),
    "Remove Arcs": (("removeReferences", "removePayloads", "removeInherits", "removeSpecializes"),
                    ("newParent", "oldName", "sourceMode", "method", "createParents")),
}
OPERATION_SHOTS = {
    "Reparent": "usd_restructure_reparent.png",
    "Rename": "usd_restructure_rename.png",
    "Duplicate": "usd_restructure_duplicate.png",
    "Remove Arcs": "usd_restructure_remove_arcs.png",
}

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QTabBar, QWidget
    from pxr import Usd

    import guitest
    from guitest import (OUT, check, class_name, finish, menu_of, node_error, plugin_problem, report, require, run,
                         section, shot, widgets_of)

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    policy = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(policy is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_policy = policy.getValue()
    navigation.setValue(CTRL_TUMBLE_PRESET)
    policy.setValue(POLICY_OWNER)

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    camera = make("USDCamera", "ShotCam", 0, 0)
    camera.getParam("primPath").setValue(OLD_CAMERA)
    camera.getParam("translate").set(*CAMERA_AT)
    card = make("USDCard", "Card", 250, 0)
    card.getParam("primPath").setValue("/Card")
    rig = make("USDXformPrim", "CardRig", 250, 100)
    rig.getParam("primPath").setValue(RIG)
    require(rig.connectInput(0, card), "connect Card into CardRig")
    merge = make("USDMerge", "Merge", 120, 200)
    require(merge.connectInput(0, camera), "connect ShotCam into Merge")
    require(merge.connectInput(1, rig), "connect CardRig into Merge")

    rename_cam = make("USDRestructure", "RenameCam", 120, 300)
    require(rename_cam.connectInput(0, merge), "connect Merge into RenameCam")
    rename_cam.getParam("operation").setValue(OPERATION_RENAME)
    rename_cam.getParam("primPattern").setValue(OLD_CAMERA)
    rename_cam.getParam("oldName").setValue("Shot*")
    rename_cam.getParam("newName").setValue("Hero*")

    move_card = make("USDRestructure", "MoveCard", 120, 400)
    require(move_card.connectInput(0, rename_cam), "connect RenameCam into MoveCard")
    move_card.getParam("operation").setValue(OPERATION_REPARENT)
    move_card.getParam("primPattern").setValue(RIG)
    move_card.getParam("newParent").setValue(NEW_PARENT)

    ball = make("USDSphere", "Ball", 500, 0)
    ball.getParam("primPath").setValue("/ball")
    box = make("USDCube", "Box", 650, 0)
    box.getParam("primPath").setValue("/box")
    pebble = make("USDSphere", "Pebble", 800, 0)
    pebble.getParam("primPath").setValue("/pebble")
    source_pair = make("USDMerge", "SourcePair", 575, 100)
    require(source_pair.connectInput(0, ball), "connect Ball into SourcePair")
    require(source_pair.connectInput(1, box), "connect Box into SourcePair")
    source = make("USDMerge", "Source", 650, 200)
    require(source.connectInput(0, source_pair), "connect SourcePair into Source")
    require(source.connectInput(1, pebble), "connect Pebble into Source")

    graft = make("USDGraft", "Graft", 400, 500)
    require(graft.connectInput(0, move_card), "connect MoveCard into Graft's Main")
    require(graft.connectInput(1, source), "connect Source into Graft's Source")
    graft.getParam("primPath").setValue(GRAFT_ROOT)

    panel_node = make("USDRestructure", "Restructure", 400, 300)
    require(panel_node.connectInput(0, merge), "connect Merge into Restructure")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(120, 650)

    probe = make("USDWrite", "Probe", 700, 500)
    counter = [0]

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and v.property("natronSceneFreeCamera") is not None)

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

    def view_input(node):
        """connectInput refuses an input that is already connected."""
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def read_stage(node, name):
        """Flattens node's scene to a fresh .usda and opens it with pxr."""
        counter[0] += 1
        path = os.path.join(work_dir, "%s%d.usda" % (name, counter[0]))
        probe.disconnectInput(0)
        require(probe.connectInput(0, node), "connect the probe writer to %s" % node.getScriptName())
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(2)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def active_prim(stage, path):
        prim = stage.GetPrimAtPath(path) if stage is not None else None
        return prim if prim and prim.IsActive() else None

    def values(node, name):
        p = node.getParam(name)
        if p is None:
            return None
        return tuple(p.getValue(i) for i in range(p.getNumDimensions()))

    def transform_state(node):
        return dict((name, values(node, name)) for name in ("translate", "rotate", "scale"))

    def near(a, b, tol=1e-6):
        return a is not None and b is not None and all(abs(x - y) <= tol * max(1.0, abs(y)) for x, y in zip(a, b))

    def focus(v):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()

    def key(v, k, modifiers=Qt.NoModifier):
        focus(v)
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def selection():
        return sorted(str(p) for p in (prop("natronSceneSelection") or []))

    def select(paths):
        QMetaObject.invokeMethod(view(), "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", list(paths)))
        QApplication.processEvents()

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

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

    def edit_nodes():
        return [n.getScriptName() for n in app.getChildren() if n.getPluginID() == "USDEditTransform"]

    def viewer_input():
        node = viewer.getInput(0)
        return node.getScriptName() if node is not None else None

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

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            hold(guis[0]).activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def menu_texts(menu):
        texts = []
        for a in menu.actions():
            texts.append(a.text().replace("&", ""))
            sub = menu_of(a)
            if sub is not None:
                texts.extend(menu_texts(hold(sub)))
        return texts

    def find_action(menu, pick):
        for a in menu.actions():
            if pick(a.text().replace("&", "")):
                return a
            sub = menu_of(a)
            if sub is not None:
                found = find_action(hold(sub), pick)
                if found is not None:
                    return found
        return None

    def open_context_menu(v):
        """The menu's exec() blocks, so it runs from a timer while the steps keep polling."""
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre),
                                                        Qt.NoModifier))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def close_menus():
        for _ in range(4):
            p = popup()
            if p is None:
                return
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()

    def pick_entry(pick, seen):
        """Steps that pick the context menu entry whose label satisfies pick, in any submenu, after
        putting every entry's label in seen; returns whether there was one."""
        activate_main_window()
        state = open_context_menu(view())
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
            return False
        menu = hold(popup())
        seen.extend(menu_texts(menu))
        action = find_action(menu, pick)
        found = action is not None and action.isEnabled()
        if found:
            action.trigger()
            QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return found

    def node_graph_view():
        graphs = [hold(g) for g in widgets_of("NodeGraph")]
        views = [v for v in graphs if v.isVisible()]
        if views:
            return views[0]
        # A finished render (renderBlocking) leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = hold(graph.parentWidget())
            while pane is not None and class_name(pane) != "TabWidget":
                pane = hold(pane.parentWidget())
            bars = [hold(b) for b in pane.findChildren(QTabBar)] if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        return None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return hold(panel)
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        guitest.close_all_panels()
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    # Holds the panel wrapper too: child wrappers die with their parent wrapper.
    combo_holder = []

    def combo_gone(w):
        return not shiboken6.isValid(w)

    def operation_combo():
        """The Operation ComboBox of the open Restructure panel, found by its entries."""
        del combo_holder[:]
        panel = panel_of(panel_node)
        if panel is None or combo_gone(panel):
            return None, []
        for w in panel.findChildren(QWidget):
            try:
                if combo_gone(w) or class_name(w) != "ComboBox" or not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
            except RuntimeError:
                continue
            if all(op in items for op in OPERATIONS):
                combo_holder.extend([panel, w])
                return w, items
        return None, []

    def operation_shown():
        combo, _ = operation_combo()
        shown = str(combo.property("natronCurrentText") or "").strip() if combo is not None else None
        del combo_holder[:]
        return shown

    def pick_operation(label):
        """Picks label in the Operation menu as a user would."""
        combo, items = operation_combo()
        require(combo is not None, "the panel has the Operation menu")
        require(label in items, "the Operation menu lists %r" % label, repr(items))
        del combo, combo_holder[:]
        state = {}

        def press():
            # The press runs the menu's own exec() loop, so it must not run inside this generator.
            target, _ = operation_combo()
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
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        require(ok, "the Operation menu opens on a click")
        menu = popup()
        action = find_action(menu, lambda t: t == label)
        enabled = action is not None and action.isEnabled()
        if enabled:
            # Return on the active entry goes through QMenu's own activation, which is what makes
            # exec() hand the entry back to the combo; QAction.trigger() leaves exec() returning nothing.
            menu.setActiveAction(action)
            QTest.keyClick(menu, Qt.Key_Return)
        del menu, action
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        require(enabled, "the Operation menu has an enabled %r" % label)
        QApplication.processEvents()

    def row(n):
        params = [graft.getParam(stem + str(n)) for stem in ROW_STEMS]
        if any(p is None for p in params):
            return None
        return tuple(p.getValue() for p in params)

    def set_row(n, row_values):
        for stem, value in zip(ROW_STEMS, row_values):
            graft.getParam(stem + str(n)).setValue(value)

    def row_count():
        return graft.getParam("sourceCount").getValue()

    def press(name):
        button = graft.getParam(name)
        if not check(button is not None, "Graft has a %s button" % name):
            return False
        button.trigger()
        return True

    def rename_section():
        section("Rename camera")
        stage = read_stage(rename_cam, "rename")
        require(stage is not None, "RenameCam flattens to a stage")
        hero = active_prim(stage, NEW_CAMERA)
        check(hero is not None and hero.GetTypeName() == "Camera",
              "the renamed scene has the Camera %s (%r)" % (NEW_CAMERA, hero.GetTypeName() if hero else None))
        check(active_prim(stage, OLD_CAMERA) is None, "the renamed scene has no active %s" % OLD_CAMERA)

        require(view_input(rename_cam), "connect the Viewer to RenameCam")
        ok = yield from wait_scene()
        require(ok, "the scene view shows RenameCam's scene (%r)" % (prop("natronSceneError"),))
        seen = []
        found = yield from pick_entry(lambda t: t == NEW_CAMERA, seen)
        report("NOTE context menu entries %r" % (seen,))
        check(found, "the Look Through menu lists %s" % NEW_CAMERA)
        check(not any(t == OLD_CAMERA or t.endswith(" " + OLD_CAMERA) for t in seen),
              "the Look Through menu does not list the old path %s" % OLD_CAMERA)
        ok = yield ("until", lambda: prop("natronSceneLookThrough") == NEW_CAMERA and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "the view looks through %s (%r)" % (NEW_CAMERA, prop("natronSceneLookThrough")))

        v = view()
        key(v, Qt.Key_L, Qt.ControlModifier)
        ok = yield ("until", lambda: bool(prop("natronSceneLockView")), POLL_TIMEOUT_S)
        check(ok, "Ctrl+L locks the view to %s" % NEW_CAMERA)
        yield settle()
        cam_before = transform_state(camera)
        rename_before = transform_state(rename_cam)
        start, delta, moves = v.rect().center(), QPoint(60, 30), 10
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        for i in range(1, moves + 1):
            mouse(v, QEvent.MouseMove, start + delta * (float(i) / moves), Qt.NoButton, Qt.LeftButton,
                  Qt.ControlModifier)
            QApplication.processEvents()
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)
        QApplication.processEvents()
        ok = yield ("until", lambda: transform_state(camera) != cam_before, POLL_TIMEOUT_S)
        cam_after = transform_state(camera)
        report("NOTE ShotCam %r -> %r; lock message %r" % (cam_before, cam_after, prop("natronSceneLockMessage")))
        check(ok and not near(cam_before["rotate"], cam_after["rotate"]),
              "a locked tumble through %s turns ShotCam's Rotate" % NEW_CAMERA)
        check(NO_CAMERA_NODE not in str(prop("natronSceneLockMessage") or ""),
              "the lock finds ShotCam through RenameCam (%r)" % (prop("natronSceneLockMessage"),))
        check(transform_state(rename_cam) == rename_before, "the locked tumble leaves RenameCam's transform knobs alone")
        yield ("sleep", SETTLE_MS)
        check(edit_undo(), "Edit > Undo is enabled after the locked tumble")
        ok = yield ("until", lambda: all(near(cam_before[k], transform_state(camera)[k]) for k in cam_before),
                    POLL_TIMEOUT_S)
        check(ok, "one Undo restores ShotCam (%r)" % (transform_state(camera),))

        key(view(), Qt.Key_L, Qt.ControlModifier)
        ok = yield ("until", lambda: prop("natronSceneLockView") is False, POLL_TIMEOUT_S)
        require(ok, "Ctrl+L unlocks the view")
        yield settle()

    def reparent_section():
        section("Reparent")
        stage = read_stage(move_card, "reparent")
        require(stage is not None, "MoveCard flattens to a stage")
        check(active_prim(stage, MOVED_RIG) is not None, "the reparented scene has %s" % MOVED_RIG)
        check(active_prim(stage, MOVED_CARD) is not None, "the card moved with its parent to %s" % MOVED_CARD)
        check(active_prim(stage, RIG) is None, "the reparented scene has no active %s" % RIG)

        require(view_input(move_card), "connect the Viewer to MoveCard")
        ok = yield from wait_scene()
        require(ok, "the scene view shows MoveCard's scene (%r)" % (prop("natronSceneError"),))
        v = view()
        key(v, Qt.Key_A)
        yield settle()
        select([MOVED_RIG])
        ok = yield ("until", lambda: selection() == [MOVED_RIG], POLL_TIMEOUT_S)
        require(ok, "the view selects %s (got %r)" % (MOVED_RIG, selection()))
        key(v, Qt.Key_T)
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok, "the translate tool draws the X arrow on %s (handles %r)" % (MOVED_RIG, sorted(handles())))
        yield settle()

        rig_before = values(rig, "translate")
        others = dict((n.getScriptName(), transform_state(n)) for n in (move_card, rename_cam, card))
        edits_before = edit_nodes()
        require(drag_x(v), "the X arrow is still drawn for the drag")
        ok = yield ("until", lambda: not near(values(rig, "translate"), rig_before), POLL_TIMEOUT_S)
        rig_after = values(rig, "translate")
        report("NOTE CardRig translate %r -> %r" % (rig_before, rig_after))
        check(ok and abs(rig_after[0] - rig_before[0]) > 1e-3, "the drag writes CardRig's translate")
        check(ok and abs(rig_after[1] - rig_before[1]) < 1e-9 and abs(rig_after[2] - rig_before[2]) < 1e-9,
              "the drag along world X moves CardRig along X only, its parent /Set being untransformed")
        for node in (move_card, rename_cam, card):
            name = node.getScriptName()
            check(transform_state(node) == others[name], "the drag leaves %s's transform knobs alone" % name)
        check(move_card.getParam("newParent").getValue() == NEW_PARENT
              and move_card.getParam("primPattern").getValue() == RIG, "the drag leaves MoveCard's move as it was")
        check(edit_nodes() == edits_before and viewer_input() == "MoveCard",
              "an owned prim adds no node (%r, Viewer on %r)" % (edit_nodes(), viewer_input()))
        ok = yield from wait_scene()
        check(ok, "the scene view shows the moved rig (%r)" % (prop("natronSceneError"),))
        check(edit_undo(), "Edit > Undo is enabled after the drag")
        ok = yield ("until", lambda: near(values(rig, "translate"), rig_before), POLL_TIMEOUT_S)
        check(ok, "one Undo restores CardRig's translate (%r)" % (values(rig, "translate"),))
        key(view(), Qt.Key_Q)
        yield from wait_scene()

    def graft_section():
        section("Graft rows")
        require(view_input(graft), "connect the Viewer to Graft")
        check(row_count() == 1, "Graft starts with one row (%r)" % (row_count(),))
        set_row(1, ROW_A)
        check(row(1) == ROW_A, "row 1 takes its values (%r)" % (row(1),))

        if press("addAfter1"):
            ok = yield ("until", lambda: row_count() == 2 and row(2) is not None, POLL_TIMEOUT_S)
            require(ok, "Add After on row 1 makes a second row (count %r)" % (row_count(),))
            check(row(1) == ROW_A, "the first row keeps its values (%r)" % (row(1),))
            check(row(2) == ROW_DEFAULTS, "the new row has the defaults (%r)" % (row(2),))
        set_row(2, ROW_C)
        if press("addAfter1"):
            ok = yield ("until", lambda: row_count() == 3 and row(3) is not None, POLL_TIMEOUT_S)
            require(ok, "Add After on row 1 again makes a third row (count %r)" % (row_count(),))
            check(row(1) == ROW_A, "the first row still keeps its values (%r)" % (row(1),))
            check(row(2) == ROW_DEFAULTS, "the row inserted below row 1 has the defaults (%r)" % (row(2),))
            check(row(3) == ROW_C, "the row below it moved down to row 3 with its values (%r)" % (row(3),))
        set_row(2, ROW_B)
        rows = (row(1), row(2), row(3))
        require(rows == (ROW_A, ROW_B, ROW_C), "the three rows hold distinct values (%r)" % (rows,))

        ok = yield from wait_scene()
        check(ok, "the scene view shows Graft's scene with three rows (%r)" % (prop("natronSceneError"),))
        check(node_error(graft) == "", "Graft has no error or warning with three rows (%r)" % (node_error(graft),))
        stage = read_stage(graft, "graft")
        require(stage is not None, "Graft flattens to a stage with three rows")
        for path in (GRAFT_A, GRAFT_B, GRAFT_C):
            check(active_prim(stage, path) is not None, "with three rows the scene has the graft %s" % path)
        check(active_prim(stage, MOVED_CARD) is not None, "the Main scene's %s comes through" % MOVED_CARD)

        if press("remove2"):
            ok = yield ("until", lambda: row_count() == 2, POLL_TIMEOUT_S)
            require(ok, "Remove on row 2 leaves two rows (count %r)" % (row_count(),))
            check(row(1) == ROW_A, "row 1 holds the original first row's values (%r)" % (row(1),))
            check(row(2) == ROW_C, "row 2 holds the original third row's values (%r)" % (row(2),))
            check(graft.getParam("sourcePath3") is None and graft.getParam("remove3") is None,
                  "no third row's knobs are left")
        ok = yield from wait_scene()
        check(ok, "the scene view shows Graft's scene with two rows (%r)" % (prop("natronSceneError"),))
        check(node_error(graft) == "", "Graft has no error or warning with two rows (%r)" % (node_error(graft),))
        stage = read_stage(graft, "graft")
        require(stage is not None, "Graft flattens to a stage with two rows")
        check(active_prim(stage, GRAFT_A) is not None, "after the removal the scene keeps %s" % GRAFT_A)
        check(active_prim(stage, GRAFT_C) is not None, "after the removal the scene keeps %s" % GRAFT_C)
        check(stage.GetPrimAtPath(GRAFT_B) is None or not stage.GetPrimAtPath(GRAFT_B),
              "after the removal the scene has no %s" % GRAFT_B)

    def check_visibility(operation):
        shown, hidden = OPERATION_KNOBS[operation]
        for name in shown:
            check(panel_node.getParam(name).getIsVisible(), "Operation %s shows %s" % (operation, name))
        for name in hidden:
            check(not panel_node.getParam(name).getIsVisible(), "Operation %s hides %s" % (operation, name))

    def screenshot_section():
        section("Screenshots")
        yield from open_panel(panel_node)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: operation_shown() == "Reparent", POLL_TIMEOUT_S)
        check(ok, "the Operation menu shows Reparent by default (%r)" % (operation_shown(),))
        check_visibility("Reparent")
        shot(OPERATION_SHOTS["Reparent"])
        for index, operation in enumerate(OPERATIONS):
            if index == OPERATION_REPARENT:
                continue
            yield from pick_operation(operation)
            ok = yield ("until", lambda: panel_node.getParam("operation").getValue() == index, POLL_TIMEOUT_S)
            check(ok, "picking %s in the panel sets Operation (%r)" % (operation, panel_node.getParam("operation").getValue()))
            ok = yield ("until", lambda: operation_shown() == operation, POLL_TIMEOUT_S)
            check(ok, "the Operation menu shows %s (%r)" % (operation, operation_shown()))
            yield ("sleep", SETTLE_MS)
            check_visibility(operation)
            shot(OPERATION_SHOTS[operation])
        yield from pick_operation("Reparent")
        ok = yield ("until", lambda: panel_node.getParam("operation").getValue() == OPERATION_REPARENT, POLL_TIMEOUT_S)
        check(ok, "picking Reparent in the panel sets Operation back")

        yield from open_panel(graft)
        ok = yield ("until", lambda: panel_of(graft) is not None and row_count() == 2, POLL_TIMEOUT_S)
        check(ok, "Graft's panel is open with its two rows")
        yield ("sleep", SETTLE_MS)
        shot("usd_graft_rows.png")

    def steps():
        gui = [w for w in widgets_of("Gui") if w.isVisible()]
        if gui:
            hold(gui[0]).resize(1920, 1080)
        require(viewer.connectInput(0, rename_cam), "connect the Viewer to RenameCam")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))

        yield from rename_section()
        yield from reparent_section()
        yield from graft_section()
        yield from screenshot_section()

        navigation.setValue(original_navigation)
        policy.setValue(original_policy)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
