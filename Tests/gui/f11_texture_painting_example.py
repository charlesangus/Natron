"""GUI variant of make_example.py: builds the example, paints a first session, saves and screenshots.

    Tests/gui/run-gui-test.sh Tests/gui/f11_texture_painting_example.py

After make_example.build(), the script opens Paint's panel, paints a red stroke across the sphere with the
mouse (strokes cannot be created from Python) in the default Direct paint model, so the strokes land in
the texture as they are painted, tumbles the view with Ctrl+left, which closes the session, saves, triggers Bake Output, saves again the project to $NATRON_EXAMPLE_OUT (default
$NATRON_GUI_TEST_OUT/texture-painting/texture-painting.ntpz) and writes example-graph-and-3d.png to
$NATRON_GUI_TEST_OUT. Mouse events go to the SceneViewport, as in Tests/gui/m53_usd_texture_paint.py.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))
sys.path.insert(0, os.path.join(ROOT, "examples", "texture-painting"))
os.environ["NATRON_EXAMPLE_NO_RUN"] = "1"

POLL_TIMEOUT_S = 30.0
BAKE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 800
NUKE_NAVIGATION = 0

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import NatronEngine
    import make_example
    from guitest import OUT, check, finish, report, require, run, section, shot, viewer_up, widgets_of

    out_path = os.environ.get("NATRON_EXAMPLE_OUT") or os.path.join(OUT, "texture-painting", "texture-painting.ntpz")
    if not os.path.isdir(os.path.dirname(out_path)):
        os.makedirs(os.path.dirname(out_path))
    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NUKE_NAVIGATION)

    try:
        nodes = make_example.build(app)
    except RuntimeError as e:
        nodes = None
        require(False, "build the example graph: %s" % (e,))
    paint = nodes["paint"]
    viewer = nodes["viewer"]
    require(viewer is not None, "a Viewer exists")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        return bool(paint.getParam("paintIdle").getValue())

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              modifiers))

    def drag(v, start, delta, modifiers=Qt.NoModifier):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, 11):
            mouse(v, QEvent.MouseMove, start + delta * (i / 10.), Qt.NoButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, start + delta, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def panel_open():
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if panel.isVisible() and any(w.text() == paint.getLabel()
                                             for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel)):
                    return True
            except RuntimeError:
                continue
        return False

    def steps():
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(bool(graphs), "the node graph is on screen")
        app.selectNode(paint, True)
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        ok = yield ("until", panel_open, POLL_TIMEOUT_S)
        require(ok, "open Paint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the Viewer shows the scene in 3D (%r)" % (v.property("natronSceneError") if v else None,))

        section("Paint")
        v.activateWindow()
        v.setFocus()
        centre = v.rect().center()
        generation = bake_generation()
        drag(v, centre - QPoint(150, 30), QPoint(300, 60))
        yield ("sleep", SETTLE_MS)
        drag(v, centre - QPoint(150, -30), QPoint(300, -60))
        section("Orbit")
        drag(v, centre, QPoint(120, 40), Qt.ControlModifier)
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "the session's strokes landed in the texture")

        section("Bake Output")
        require(bool(app.saveProjectAs(out_path)), "save the project first, so [Project] in the bake paths resolves")
        generation = bake_generation()
        paint.getParam("bakeOutput").trigger()
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "Bake Output landed")
        report("NOTE Baked Output: %r" % (paint.getParam("bakedOutput").getValue(),))
        yield ("sleep", SETTLE_MS)

        section("Save")
        check(bool(app.saveProjectAs(out_path)), "saved " + out_path)
        shot("example-graph-and-3d.png")
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
