"""Painting in the 3D view is the paint node's Node Handle tool.

Graph: USDRead(texture-paint-quad.usda) into USDTexturePaint (Paint Model Direct, Tile Resolution 1K), viewed
in 3D by Viewer1, with the Ctrl tumble navigation preset (plain left drags reach the brush) and the Owner
transform target.

Checks:
  - opening USDTexturePaint's settings panel turns the view's tool (natronSceneTransformTool) to nodeHandle;
  - with Translate picked and the quad selected, the translate gizmo is drawn (natronSceneTransformHandles) and a
    drag from its centre is taken by the gizmo (natronSceneTransformDrags), adds no stroke to the paint and bakes
    nothing. The view records that drag only (natronSceneTransformRecordOnly): a committed one would insert a
    USDEditTransform and open its panel, making it the Node Handle tool's node in place of the paint;
  - with Node Handle picked again, no gizmo is drawn and a drag across the quad paints a stroke.

Mouse events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and
results.txt go to $NATRON_GUI_TEST_OUT. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
OWNER = 0
DIRECT = 1
TILE_1K = 0
QUAD = "/World/Quad"
STALE_CUE = "Updating scene"
DRAG_STEPS = 20
DRAG_STEP_MS = 16
# Long enough for a stroke a drag would have started to land on the knobs.
QUIET_MS = 1500
# The translate gizmo's centre box; any drawn handle is dragged when it is missing.
CENTRE_BOX = 12

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

    import guitest
    from guitest import FIXTURES, check, plugin_problem, report, require, run, section, viewer_up, widgets_of

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    transform_target = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(transform_target is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_target = transform_target.getValue()
    end_run = guitest.finish

    def finish_restoring_settings():
        navigation.setValue(original_navigation)
        transform_target.setValue(original_target)
        end_run()

    # finish() exits the process at once, a failed require() included, so a try/finally in steps() would not run.
    guitest.finish = finish_restoring_settings
    navigation.setValue(CTRL_TUMBLE_PRESET)
    transform_target.setValue(OWNER)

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

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def settled():
        return (scene_drawn() and paint_idle() and not int(prop("natronScenePaintOverlayCount") or 0)
                and STALE_CUE not in str(prop("natronSceneStaleCueText") or ""))

    def tool():
        return str(prop("natronSceneTransformTool"))

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def strokes():
        try:
            return len(paint.getRotoContext().getBaseLayer().getChildren())
        except Exception as e:
            require(False, "the paint's strokes are readable (%r)" % (e,))

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button,
                                              buttons, Qt.NoModifier))

    def drag(v, start, delta, back=False):
        """A left drag from start by delta; with back, it returns to start before the release."""
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        path = [delta * (i / float(DRAG_STEPS)) for i in range(1, DRAG_STEPS + 1)]
        if back:
            path += [delta * (1. - i / float(DRAG_STEPS)) for i in range(1, DRAG_STEPS + 1)]
        for offset in path:
            yield ("sleep", DRAG_STEP_MS)
            mouse(v, QEvent.MouseMove, start + offset, Qt.NoButton, Qt.LeftButton)
        yield ("sleep", DRAG_STEP_MS)
        mouse(v, QEvent.MouseButtonRelease, start + path[-1], Qt.LeftButton, Qt.NoButton)

    def control(bar_name, name):
        for tab in widgets_of("ViewerTab"):
            if not tab.isVisible():
                continue
            held.append(tab)
            bar = tab.findChild(QWidget, bar_name)
            if bar is None:
                continue
            held.append(bar)
            found = [w for w in bar.findChildren(QWidget) if w.objectName() == name]
            if found:
                held.append(found[0])
                return found[0]
        return None

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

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

    def select(paths):
        QMetaObject.invokeMethod(view(), "selectPaths", Qt.DirectConnection, Q_ARG("QStringList", list(paths)))
        QApplication.processEvents()

    def steps():
        require(paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        view3d = viewer.getParam("view3D")
        require(view3d is not None, "the Viewer has a view3D parameter")
        view3d.setValue(True)
        require(viewer.connectInput(0, paint), "connect the Viewer to USDTexturePaint")
        colour = paint.getParam("strokeColorButton")
        for dim, value in enumerate((1., 0., 0.)):
            colour.setValue(value, dim)
        paint.getParam("tileResolution").setValue(TILE_1K)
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
        ok = yield ("until", scene_drawn, SETTLE_TIMEOUT_S)
        require(ok, "the 3D view shows the quad (%r)" % (prop("natronSceneError"),))
        check(tool() != "nodeHandle", "with no panel open the tool is not Node Handle (%s)" % (tool(),))

        section("open")
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        view().update()
        ok = yield ("until", lambda: tool() == "nodeHandle", POLL_TIMEOUT_S)
        check(ok, "opening the paint panel turns the tool to Node Handle (%s)" % (tool(),))
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        require(ok, "the view settles")

        v = view()
        v.activateWindow()
        v.setFocus()
        width = v.width()
        height = v.height()

        section("translate")
        pick_tool("sceneToolTranslate", "Translate")
        ok = yield ("until", lambda: tool() == "translate", POLL_TIMEOUT_S)
        require(ok, "Translate is picked (%s)" % (tool(),))
        select([QUAD])
        v.update()
        ok = yield ("until", lambda: bool(handles()), POLL_TIMEOUT_S)
        require(ok, "with Translate the quad's gizmo is drawn")
        drawn = handles()
        start = drawn.get(CENTRE_BOX, list(drawn.values())[0])
        before = (strokes(), bake_generation())
        drags_before = int(prop("natronSceneTransformDrags") or 0)
        v.setProperty("natronSceneTransformRecordOnly", True)
        yield from drag(v, start, QPointF(width * 0.1, 0.), back=True)
        yield ("sleep", QUIET_MS)
        ok = yield ("until", settled, SETTLE_TIMEOUT_S)
        v.setProperty("natronSceneTransformRecordOnly", False)
        require(ok, "the view settles after the gizmo drag")
        drags = int(prop("natronSceneTransformDrags") or 0)
        check(drags > drags_before, "the gizmo takes the Translate drag (%d -> %d drags)" % (drags_before, drags))
        after = (strokes(), bake_generation())
        check(after == before, "a Translate gizmo drag adds no stroke and bakes nothing (%r -> %r)" % (before, after))
        check(tool() == "translate", "the gizmo drag leaves Translate picked (%s)" % (tool(),))

        section("node handle")
        pick_tool("sceneToolNodeHandle", "Node Handle")
        ok = yield ("until", lambda: tool() == "nodeHandle", POLL_TIMEOUT_S)
        require(ok, "Node Handle is picked (%s)" % (tool(),))
        v.update()
        ok = yield ("until", lambda: not handles(), POLL_TIMEOUT_S)
        check(ok, "with Node Handle on the paint node no gizmo is drawn (%r)" % (handles(),))
        before = (strokes(), bake_generation())
        yield from drag(v, QPointF(width * 0.4, height * 0.5), QPointF(width * 0.2, 0.))
        ok = yield ("until", lambda: settled() and bake_generation() > before[1], SETTLE_TIMEOUT_S)
        check(ok, "with Node Handle a drag paints and bakes (generation %d -> %d)" % (before[1], bake_generation()))
        check(strokes() > before[0], "with Node Handle a drag adds a stroke (%d -> %d)" % (before[0], strokes()))
        report("NOTE m879 tool %s, handles %r" % (tool(), handles()))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        import guitest
        guitest.finish()
    except (NameError, ImportError):
        traceback.print_exc()
        os._exit(1)
