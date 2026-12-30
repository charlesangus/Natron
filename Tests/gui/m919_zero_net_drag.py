"""A drag of the scene view's transform widget that ends where it started inserts nothing.

Graph: USDRead(scene-reference.usda) into Viewer1; the box /World/Box comes from the file and has no
owner node, so with the Owner policy a real drag of it inserts a USDEditTransform.

Checks, with the Owner policy and the translate tool:
  - the X arrow dragged 100 px away and back to its start inside one press, then released, adds no
    node, leaves the Viewer on the Read and leaves the Edit > Undo entry as it was;
  - the X arrow dragged 100 px and released inserts one USDEditTransform with pattern /World/Box.

Mouse and key events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0
only if every check passed.
"""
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
BOX = "/World/Box"
POLICY_OWNER = 0
TRANSLATE_X = 0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow

    from guitest import FIXTURES, check, class_name, finish, menu_of, plugin_problem, require, run, widgets_of

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    policy = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(policy is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_policy = policy.getValue()
    navigation.setValue(NUKE_PRESET)
    policy.setValue(POLICY_OWNER)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.setScriptName("Read")
    usd.setPosition(0, 0)
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)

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

    def key(v, k):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, Qt.NoModifier)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def edit_nodes():
        return [n for n in app.getChildren() if n.getPluginID() == "USDEditTransform"]

    def viewer_input():
        node = viewer.getInput(0)
        return node.getScriptName() if node is not None else None

    def undo_text():
        """The text of the enabled Edit > Undo entry, None when there is none."""
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or class_name(win) != "Gui" or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().replace("&", "").lower().startswith("undo") and a.isEnabled():
                            return a.text()
        return None

    def drag_x(v, away_and_back):
        """Drags the X arrow 100 px right; with away_and_back, drags it back to its start before the release."""
        pixels = handles()
        if TRANSLATE_X not in pixels:
            return False
        start = pixels[TRANSLATE_X]
        end = start + QPointF(100.0, 0.0)
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
        if away_and_back:
            for i in range(9, -1, -1):
                mouse(v, QEvent.MouseMove, start + (end - start) * (i / 10.0), Qt.NoButton, Qt.LeftButton)
            end = start
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return True

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to Read")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        key(v, Qt.Key_A)
        yield settle()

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
        key(v, Qt.Key_T)
        require(click(v, box) == [BOX], "a click selects the box (got %r)" % (selection(),))
        yield settle()

        nodes_before = len(app.getChildren())
        undo_before = undo_text()
        require(drag_x(v, True), "the translate tool draws the X arrow on the box")
        # A release while the stage is busy is deferred until it is free.
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()
        check(len(app.getChildren()) == nodes_before, "a zero-net drag adds no node (%d -> %d)" % (nodes_before, len(app.getChildren())))
        check(edit_nodes() == [], "and no USDEditTransform exists")
        check(viewer_input() == "Read", "and the Viewer still shows Read (got %r)" % (viewer_input(),))
        check(undo_text() == undo_before, "and the Undo entry is unchanged (%r -> %r)" % (undo_before, undo_text()))
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield settle()

        require(drag_x(v, False), "the X arrow is drawn on the box after the zero-net drag")
        yield ("until", lambda: len(edit_nodes()) == 1, POLL_TIMEOUT_S)
        created = edit_nodes()
        check(len(created) == 1, "a real drag inserts one USDEditTransform (got %d)" % len(created))
        if len(created) == 1:
            check(created[0].getParam("primPattern").getValue() == BOX, "with the box as its pattern")
            check(undo_text() != undo_before, "and adds an Undo entry")
        yield ("sleep", SETTLE_MS)

        policy.setValue(original_policy)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
