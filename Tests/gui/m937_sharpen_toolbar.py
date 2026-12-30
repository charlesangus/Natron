"""The viewer's brush toolbar offers Sharpen next to Blur while a USDTexturePaint paints in the 3D view.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint into Viewer1, the Viewer in 3D, USDTexturePaint's
settings panel open so the view paints into it, Paint Model Direct. No stroke is painted.

The visible ViewerToolButton holding the BlurTool action must hold a SharpenTool action right after it, with an
icon. Triggering that action must make it the button's picked tool (its default action, the button down), and
with the pointer over the quad the view must draw the brush ring (natronScenePaintBrushRing), which it does only
for a paint brush tool. The Effect tool menu is then opened, so Blur, Sharpen and Smear show, and the toolbar with
the menu is grabbed from the screen to $NATRON_GUI_TEST_OUT/m937_toolbar.png. The menu must lie on the screen.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's widgets under
Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
SETTLE_MS = 500
DIRECT = 1
SCREENSHOT_MARGIN = 8

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, QRect, Qt, QTimer
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

    from guitest import (FIXTURES, OUT, check, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)
    import guitest

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("filename").setValue(scene_path)
    paint = app.createNode("USDTexturePaint")
    require(paint is not None, "create USDTexturePaint", plugin_problem("USDTexturePaint"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    paint.setPosition(0, 100)
    viewer.setPosition(0, 200)

    held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is None or bool(knob.getValue())

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              Qt.NoModifier))

    def switch_button():
        for tab in widgets_of("ViewerTab"):
            if tab.isVisible():
                held.append(tab)
                button = tab.findChild(QWidget, "viewer3DButton")
                if button is not None:
                    held.append(button)
                return button
        return None

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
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

    def tool_id(action):
        data = action.data()
        return str(data[1]) if data and len(data) > 1 else None

    def effect_button():
        """The visible toolbar button holding the BlurTool action, and its actions' tool ids in order."""
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                actions = button.actions()
                ids = [tool_id(a) for a in actions]
                if "BlurTool" in ids:
                    held.append(button)
                    held.extend(actions)
                    return button, actions, ids
            except RuntimeError:
                continue
        return None, [], []

    def open_popup():
        popup = QApplication.activePopupWidget()
        return popup if popup is not None and popup.isVisible() else None

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
        paint.getParam("paintModel").setValue(DIRECT)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        if not ok:
            button = switch_button()
            require(button is not None and button.isEnabled(), "the toolbar's 3D button is enabled")
            if not button.isChecked():
                button.click()
            ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the Viewer shows USDTexturePaint in 3D")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the quad (%r)" % (v.property("natronSceneError") if v else None,))
        ok = yield ("until", paint_idle, SETTLE_TIMEOUT_S)
        check(ok, "the paint is idle before the tool is picked")

        section("Sharpen in the Effect tool button")
        ok = yield ("until", lambda: effect_button()[0] is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer toolbar shows the button holding the Blur tool")
        button, actions, ids = effect_button()
        report("NOTE m937 Effect tool button actions: %r" % (ids,))
        require("SharpenTool" in ids, "the Blur tool's button holds the Sharpen tool (%r)" % (ids,))
        check(ids.index("SharpenTool") == ids.index("BlurTool") + 1,
              "Sharpen is listed right after Blur (%r)" % (ids,))
        sharpen = actions[ids.index("SharpenTool")]
        check(not sharpen.icon().isNull(), "the Sharpen action has an icon")
        check(sharpen.text().replace("&", "") == "Sharpen Tool", "the Sharpen action reads Sharpen Tool (%r)" % (
            sharpen.text(),))

        section("Picking Sharpen")
        sharpen.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: button.defaultAction() is not None and tool_id(button.defaultAction()) == "SharpenTool",
                    POLL_TIMEOUT_S)
        current = button.defaultAction()
        check(ok, "the button shows Sharpen as its picked tool (%r)" % (tool_id(current) if current else None,))
        check(button.isDown(), "the Effect tool button is down once Sharpen is picked")
        v = view()
        v.activateWindow()
        v.setFocus()
        over_quad = QPoint(int(v.width() * 0.5), int(v.height() * 0.45))
        mouse(v, QEvent.MouseMove, over_quad, Qt.NoButton, Qt.NoButton)
        v.update()

        def ring_drawn():
            ring = v.property("natronScenePaintBrushRing")
            return bool(ring) and len(ring) == 3 and ring[2] > 0

        ok = yield ("until", ring_drawn, POLL_TIMEOUT_S)
        check(ok, "the view draws the brush ring for Sharpen (%r)" % (v.property("natronScenePaintBrushRing"),))
        mouse(v, QEvent.MouseMove, QPoint(int(v.width() * 0.9), int(v.height() * 0.9)), Qt.NoButton, Qt.NoButton)

        section("Toolbar screenshot")
        # The button's popup runs its own event loop until it closes, so it opens from a timer and this
        # generator goes on inside that loop.
        QTimer.singleShot(0, lambda: button.showMenu())
        ok = yield ("until", lambda: open_popup() is not None, POLL_TIMEOUT_S)
        check(ok, "the Effect tool menu opens")
        popup = open_popup()
        path = os.path.join(OUT, "m937_toolbar.png")
        if popup is not None:
            held.append(popup)
            yield ("sleep", SETTLE_MS)
            menu_ids = [tool_id(a) for a in popup.actions()]
            check(menu_ids[:len(ids)] == ids, "the menu lists the button's tools in order (%r)" % (menu_ids,))
            menu_rect = QRect(popup.mapToGlobal(QPoint(0, 0)), popup.size())
            screen = QGuiApplication.primaryScreen()
            check(screen.geometry().contains(menu_rect),
                  "the Effect tool menu lies on the %dx%d screen (%r)" % (
                      screen.geometry().width(), screen.geometry().height(), menu_rect))
            toolbar = button.parentWidget()
            held.append(toolbar)
            area = QRect(toolbar.mapToGlobal(QPoint(0, 0)), toolbar.size()).united(menu_rect)
            area = area.adjusted(-SCREENSHOT_MARGIN, -SCREENSHOT_MARGIN, SCREENSHOT_MARGIN, SCREENSHOT_MARGIN)
            area = area.intersected(screen.geometry())
            image = screen.grabWindow(0, area.x(), area.y(), area.width(), area.height()).toImage()
            saved = image.save(path)
            popup.close()
            QApplication.processEvents()
            check(saved and os.path.getsize(path) > 0, "the toolbar screenshot is written (%s)" % (path,))
            report("NOTE m937 toolbar screenshot saved to %s (%dx%d)" % (path, image.width(), image.height()))
        yield ("sleep", SETTLE_MS)
        current = button.defaultAction()
        check(current is not None and tool_id(current) == "SharpenTool",
              "Sharpen stays picked once the menu closes (%r)" % (tool_id(current) if current else None,))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        guitest.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
