"""The Viewer's 3D switch for image nodes: USDRender and USDTexturePaint shown in 3D, and back to 2D.

Graph: USDRead(scene-reference.usda) into USDRender into Viewer1. The fixture has the camera /World/Cam.
Checks, in order:
  - Viewing the USDRender, the toolbar's 3D button (viewer3DButton) is enabled and unchecked, and the
    viewer shows the 2D render, not the scene view.
  - Clicking it shows the scene view with the USDRead's scene. The Look Through menu's first entry is
    "Render Camera (/World/Cam)", picking it looks through that camera (Free Camera is picked again
    after), and the Scene Graph panel lists
    the USDRead's prims and nothing of the viewer's private preview root.
  - Both toolbar rows fit the default viewer pane in 2D and in 3D, measured before the Scene Graph
    panel is split in beside the viewer.
  - A USDRead of texture-paint-quad.usda on A has the button checked and disabled (a scene is always
    3D). A red stroke is painted and baked into a
    USDTexturePaint on that USDRead as m53_usd_texture_paint.py does. Viewing the USDTexturePaint shows
    the quad in 3D with red pixels from the stroke and others from the rest of the texture, and the
    Scene Graph panel still has no __NatronViewerPreview.
  - Moving A to a Constant gives the 2D image with the button disabled and the view3D knob still on.
    Moving back to the USDTexturePaint gives 3D again.
  - The project is saved with the USDRender on A, reset and reopened: the viewer opens in 3D.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt
go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
BAKE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
NUKE = 0
MIN_RED_PIXELS = 20
CAMERA_PATH = "/World/Cam"
RENDER_CAMERA_LABEL = "Render Camera (%s)" % CAMERA_PATH
PREVIEW_ROOT = "__NatronViewerPreview"
PROJECT_NAME = "m430_viewer_2d_3d_switch.ntpz"
DIALOG_POLL_MS = 200

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QModelIndex, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMessageBox, QTreeView, QWidget

    from guitest import (FIXTURES, OUT, check, class_name, finish, menu_of, plugin_problem, report, require, run,
                         section, shot, viewer_up, widgets_of)

    PATH_ROLE = Qt.UserRole + 1

    scene_path = os.path.join(FIXTURES, "scene-reference.usda")
    quad_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)
    require(os.path.isfile(quad_path), "fixture exists: " + quad_path)
    work_dir = os.path.join(OUT, "fixtures", "m430")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NUKE)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    scene = app.createNode("USDRead")
    require(scene is not None, "create USDRead", plugin_problem("USDRead"))
    scene.getParam("filename").setValue(scene_path)
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    scene.setPosition(0, 0)
    render.setPosition(0, 100)
    viewer.setPosition(0, 200)

    state = {"viewer": viewer, "paint": None, "quad": None}

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")

    def image_shown():
        return view() is None and viewer_up()

    def tab():
        for t in widgets_of("ViewerTab"):
            if t.isVisible():
                return hold(t)
        return None

    def switch_button():
        t = tab()
        if t is None:
            return None
        try:
            return hold(t.findChild(QWidget, "viewer3DButton"))
        except RuntimeError:
            return None

    def button_state():
        b = switch_button()
        return (b.isEnabled(), b.isChecked()) if b is not None else (None, None)

    def button_is(enabled, checked):
        return lambda: button_state() == (enabled, checked)

    def set_a(node):
        """Points the viewer's input 0 at node: connectInput refuses an input that is already connected."""
        state["viewer"].disconnectInput(0)
        return state["viewer"].connectInput(0, node)

    def view3d_knob():
        return bool(state["viewer"].getParam("view3D").getValue())

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def row_fits(row, owner, what):
        """Every visible control of row lies inside it, and the row is inside owner."""
        parts = []
        for w in row.children():
            try:
                if isinstance(w, QWidget) and w.isVisible():
                    parts.append(hold(w))
            except RuntimeError:
                continue
        parts.sort(key=lambda w: w.x())
        check(len(parts) > 0, "%s has visible controls" % what)
        check(row.width() <= owner.width(), "%s (%d) is no wider than the ViewerTab (%d)" % (what, row.width(), owner.width()))
        check(row.sizeHint().width() <= row.width(), "%s needs %d px of its %d" % (what, row.sizeHint().width(), row.width()))
        for w in parts:
            right = w.x() + w.width()
            check(w.x() >= 0 and right <= row.width(), "%s: %s %r lies inside it (x %d..%d of %d)"
                  % (what, class_name(w), w.objectName(), w.x(), right, row.width()))
        for left, right in zip(parts, parts[1:]):
            check(left.x() + left.width() <= right.x(), "%s: %s %r does not overlap %s %r"
                  % (what, class_name(left), left.objectName(), class_name(right), right.objectName()))

    def both_rows_fit():
        t = tab()
        b = switch_button()
        require(t is not None and b is not None, "the ViewerTab has the 3D button")
        first = None
        for label in t.findChildren(QLabel):
            try:
                if label.isVisible() and label.text() == "A:":
                    first = hold(label.parentWidget())
                    break
            except RuntimeError:
                continue
        require(first is not None, "found the first toolbar row (the parent of the A: label)")
        second = hold(b.parentWidget())
        check(second is not first, "the 3D button is in a second row")
        row_fits(first, t, "the first row")
        row_fits(second, t, "the second row")

    def scene_graph_panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def tree_model():
        p = scene_graph_panel()
        try:
            tree = p.findChild(QTreeView, "sceneGraphTree") if p is not None else None
            return hold(tree.model()) if tree is not None else None
        except RuntimeError:
            return None

    def top_paths():
        m = tree_model()
        if m is None:
            return []
        try:
            while m.canFetchMore(QModelIndex()):
                m.fetchMore(QModelIndex())
            return [str(m.index(r, 0, QModelIndex()).data(PATH_ROLE)) for r in range(m.rowCount(QModelIndex()))]
        except RuntimeError:
            return []

    def graph_shows_world():
        return top_paths() == ["/World"]

    def open_menu(v):
        """The menu's exec() blocks, so it runs from a timer while the steps keep polling."""
        st = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre),
                                                        Qt.NoModifier))
            st["closed"] = True

        QTimer.singleShot(0, go)
        return st

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def look_through_entries(menu):
        for a in menu.actions():
            if a.text().replace("&", "") == "Look Through":
                sub = menu_of(a)
                if sub is not None:
                    return [x for x in sub.actions() if x.text() and not x.isSeparator()]
        return None

    def pick_look_through(label):
        """Opens the 3D view's menu and picks the Look Through entry named label; yields the entry names."""
        v = view()
        if v is None:
            return None
        menu_state = open_menu(v)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        entries = look_through_entries(hold(QApplication.activePopupWidget())) or []
        names = [e.text().replace("&", "") for e in entries]
        for e in entries:
            if e.text().replace("&", "") == label:
                e.trigger()
                break
        QApplication.processEvents()
        close_menus()
        ok = yield ("until", lambda: menu_state.get("closed", False), POLL_TIMEOUT_S)
        check(ok, "the 3D view's context menu closes")
        return names

    def dismissing_dialogs(call):
        """Runs call() while a timer closes any message box, which would otherwise block the script."""
        seen = []

        def answer():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox):
                seen.append(box.text())
                button = box.button(QMessageBox.StandardButton.Discard)
                if button is not None:
                    button.click()
                else:
                    box.done(0)

        timer = QTimer()
        timer.timeout.connect(answer)
        timer.start(DIALOG_POLL_MS)
        try:
            result = call()
        finally:
            timer.stop()
            timer = None
        return result, seen

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, delta, modifiers=Qt.NoModifier):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + delta * (i / 10.), Qt.NoButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def red_and_other_pixels():
        """Counts of strongly red pixels and of non-red ones that differ from the view's corner, on screen."""
        v = view()
        if v is None:
            return 0, 0
        origin = v.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        background = image.pixelColor(origin.x() + 4, origin.y() + 4)
        red = other = 0
        for y in range(origin.y(), origin.y() + v.height(), 2):
            for x in range(origin.x(), origin.x() + v.width(), 2):
                c = image.pixelColor(x, y)
                if c.red() > 150 and c.green() < 80 and c.blue() < 80:
                    red += 1
                elif abs(c.red() - background.red()) + abs(c.green() - background.green()) + abs(c.blue() - background.blue()) > 30:
                    other += 1
        return red, other

    def render_drawn():
        """Whether the 2D viewer shows the render: some of the box's red-orange pixels on screen."""
        gls = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if not gls:
            return False
        gl = gls[0]
        origin = gl.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        reddish = 0
        for y in range(origin.y(), origin.y() + gl.height(), 4):
            for x in range(origin.x(), origin.x() + gl.width(), 4):
                c = image.pixelColor(x, y)
                if c.red() > 100 and c.red() > c.green() + 40 and c.red() > c.blue() + 40:
                    reddish += 1
        return reddish >= MIN_RED_PIXELS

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

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return views[0] if views else None

    def bake_generation():
        return int(state["paint"].getParam("bakeGeneration").getValue())

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(set_a(render), "connect the Viewer to the USDRender")
        require(render.connectInput(0, scene), "connect the USDRender to the USDRead")
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: switch_button() is not None, POLL_TIMEOUT_S)
        require(ok, "the toolbar has viewer3DButton")

        section("USDRender in 2D")
        ok = yield ("until", button_is(True, False), POLL_TIMEOUT_S)
        check(ok, "the 3D button is enabled and unchecked on a USDRender (%r)" % (button_state(),))
        check(not view3d_knob(), "view3D is off")
        check(image_shown(), "the viewer shows the 2D image, not the scene view")
        # The Render Camera entry is the camera the last render looked through, so the render must land first.
        ok = yield ("until", render_drawn, POLL_TIMEOUT_S)
        check(ok, "the 2D viewer shows the render")
        both_rows_fit()
        shot("m430-usdrender-2d.png")

        section("USDRender in 3D")
        switch_button().click()
        ok = yield ("until", lambda: view() is not None and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the scene (%r)" % (prop("natronSceneError"),))
        check(view3d_knob(), "clicking the button turns view3D on")
        check(button_state() == (True, True), "the button is enabled and checked (%r)" % (button_state(),))
        both_rows_fit()
        shot("m430-usdrender-3d.png")

        v = view()
        home = v
        while home is not None and class_name(home) != "TabWidget":
            home = home.parentWidget()
        require(home is not None, "the scene view is in a pane")
        # Split a pane other than the viewer's, so that the viewer keeps the full pane width in every screenshot.
        other = None
        for tw in widgets_of("TabWidget"):
            try:
                if tw.objectName() != home.objectName() and tw.isVisible():
                    other = hold(tw)
                    break
            except RuntimeError:
                continue
        require(other is not None, "there is a pane besides the viewer's")
        split = app.getTabWidget(other.objectName()).splitHorizontally()
        require(split is not None, "split a pane besides the viewer's")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel into it")
        split = None
        ok = yield ("until", graph_shows_world, POLL_TIMEOUT_S)
        check(ok, "the Scene Graph lists the USDRead's /World and nothing else (%r)" % (top_paths(),))

        check(prop("natronSceneLookThrough", "") == "", "the view does not look through a camera by itself")
        names = yield from pick_look_through(RENDER_CAMERA_LABEL)
        require(bool(names), "the 3D view's context menu has a Look Through submenu with entries")
        report("NOTE Look Through entries: %r" % (names,))
        check(names[0] == RENDER_CAMERA_LABEL, "the first Look Through entry is %r (got %r)" % (RENDER_CAMERA_LABEL, names[0]))
        ok = yield ("until", lambda: prop("natronSceneLookThrough") == CAMERA_PATH, POLL_TIMEOUT_S)
        check(ok, "picking it looks through %s (%r)" % (CAMERA_PATH, prop("natronSceneLookThrough")))
        yield ("sleep", SETTLE_MS)
        shot("m430-usdrender-look-through.png")
        names = yield from pick_look_through("Free Camera")
        require(bool(names), "the Look Through submenu opens again")
        ok = yield ("until", lambda: prop("natronSceneLookThrough", "") == "", POLL_TIMEOUT_S)
        require(ok, "picking Free Camera leaves the render camera (%r)" % (prop("natronSceneLookThrough"),))

        section("Scene on A")
        quad = app.createNode("USDRead")
        require(quad is not None, "create the quad USDRead", plugin_problem("USDRead"))
        quad.getParam("filename").setValue(quad_path)
        paint = app.createNode("USDTexturePaint")
        require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
        quad.setPosition(300, 0)
        paint.setPosition(300, 100)
        state["quad"], state["paint"] = quad, paint
        tile_path = os.path.join(work_dir, "tile.png")
        write = app.createWriter(tile_path)
        require(write is not None, "create a Write for the output tile")
        write.setPosition(500, 200)
        require(paint.connectInput(0, quad), "connect USDTexturePaint to the quad USDRead")
        require(write.connectInput(0, paint), "connect the Write to USDTexturePaint")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        paint.getParam("bakeOutputPath").setValue(os.path.join(work_dir, "baked.<UDIM>.exr"))
        require(set_a(quad), "view the quad USDRead")
        ok = yield ("until", lambda: view() is not None and scene_drawn() and button_state() == (False, True), POLL_TIMEOUT_S)
        check(ok, "a USDRead on A shows 3D, with the button checked and disabled (%r)" % (button_state(),))
        shot("m430-scene-on-a.png")

        section("Paint")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the quad (%r)" % (prop("natronSceneError"),))
        v = view()
        v.activateWindow()
        v.setFocus()
        generation = bake_generation()
        centre = v.rect().center()
        drag(v, centre - QPoint(120, 40), QPoint(240, 80))
        drag(v, centre, QPoint(160, 60), Qt.ControlModifier)
        ok = yield ("until", lambda: bake_generation() > generation, BAKE_TIMEOUT_S)
        require(ok, "the stroke's bake landed (bakeGeneration %d, was %d)" % (bake_generation(), generation))
        yield ("sleep", SETTLE_MS)

        section("USDTexturePaint in 3D")
        require(set_a(paint), "view the USDTexturePaint")
        ok = yield ("until", lambda: view() is not None and scene_drawn() and button_state() == (True, True), POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the USDTexturePaint's scene (%r, %r)" % (button_state(), prop("natronSceneError")))
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        yield ("sleep", 2 * SETTLE_MS)
        shot("m430-usdtexturepaint-3d.png")
        red, other = red_and_other_pixels()
        report("NOTE red pixels %d, other pixels %d" % (red, other))
        check(red >= MIN_RED_PIXELS, "the quad shows the red stroke (%d red pixels, need %d)" % (red, MIN_RED_PIXELS))
        check(other > 0, "the rest of the texture shows beside the stroke (%d other pixels)" % other)
        ok = yield ("until", lambda: not any(PREVIEW_ROOT in p for p in top_paths()) and bool(top_paths()), POLL_TIMEOUT_S)
        check(ok, "the Scene Graph has no %s (%r)" % (PREVIEW_ROOT, top_paths()))

        section("Back to 2D")
        constant = app.createNode("Constant")
        require(constant is not None, "create a Constant")
        constant.setPosition(600, 0)
        require(set_a(constant), "move A to the Constant")
        ok = yield ("until", lambda: image_shown() and button_state()[0] is False, POLL_TIMEOUT_S)
        check(ok, "the viewer shows 2D with the button disabled (%r, scene view %r)" % (button_state(), view() is not None))
        check(view3d_knob(), "view3D keeps its value")
        shot("m430-constant-2d.png")
        require(set_a(paint), "move A back to the USDTexturePaint")
        ok = yield ("until", lambda: view() is not None and scene_drawn() and button_state() == (True, True), POLL_TIMEOUT_S)
        check(ok, "the 3D view is back (%r, %r)" % (button_state(), prop("natronSceneError")))

        section("Save and reopen")
        require(set_a(render), "move A to the USDRender")
        ok = yield ("until", lambda: view() is not None and scene_drawn() and button_state() == (True, True), POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the USDRender (%r, %r)" % (button_state(), prop("natronSceneError")))
        project = os.path.join(OUT, PROJECT_NAME)
        require(app.saveProjectAs(project), "save the project to " + project)
        require(os.path.isfile(project), "the saved project is at " + project)
        reset, asked = dismissing_dialogs(app.resetProject)
        require(reset, "reset the project (dialogs: %r)" % (asked,))
        yield ("sleep", SETTLE_MS)
        reloaded, asked = dismissing_dialogs(lambda: app.loadProject(project))
        require(reloaded is not None and not asked, "reopen %s (dialogs: %r)" % (project, asked))
        reopened = reloaded.getNode("Viewer1")
        require(reopened is not None, "the Viewer is back after reopening")
        state["viewer"] = reopened
        ok = yield ("until", lambda: view() is not None and scene_drawn() and button_state() == (True, True), BAKE_TIMEOUT_S)
        check(ok, "the viewer opens in 3D on the USDRender (%r, %r)" % (button_state(), prop("natronSceneError")))
        check(view3d_knob(), "view3D is saved with the project")
        shot("m430-reopened.png")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
