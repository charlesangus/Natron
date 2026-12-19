"""Cryptomatte picking in the viewer, on a Natron Utility render.

Scene (a stage the script writes with pxr): a sphere at the left of the frame and another at the
right, seen by a camera straight on. Graph: USDRead into USDRenderSettings (Default Renderer Natron
Utility, Custom AOVs rows for color and CryptoObject00) into a USDRender with Renderer Natron Utility,
into a Cryptomatte with Matte Only on, into Viewer1. In a 1920x1080 window the script:
  - waits for the Cryptomatte's Layer menu to list CryptoObject, which the render's metadata brings;
  - turns on the Pick knob's picker button and Ctrl+clicks the left sphere in the viewer: Pick takes
    the clicked position and the Matte List becomes the left sphere's manifest name;
  - checks on screen that the matte covers the left sphere and not the right one or the background,
    and saves m290-cryptomatte-picked.png (the viewer) and m290-cryptomatte-window.png;
  - turns on the Remove knob's picker button instead and Ctrl+clicks the left sphere again: the Matte
    List empties.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    NATRON_GUI_TEST_OUT=build/m290-shots GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m290_cryptomatte_pick.py build/fast/App/Natron
Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
WATCHDOG_S = 280
SETTLE_MS = 500
FORMAT_W = 480
FORMAT_H = 270
UTILITY_ID = "HdNatronUtilityRendererPlugin"
CRYPTO_SET = "CryptoObject"
LEFT_PRIM = "LeftSphere"
RIGHT_PRIM = "RightSphere"
# The camera sees 12 units across at the spheres' depth, so a sphere at x = -2 sits a third of the
# way across the frame and one at x = +2 two thirds of the way, each 48 pixels in radius.
SPHERE_X = 2.0
SPHERE_RADIUS = 1.2
CAMERA_Z = 8.0
LEFT = (FORMAT_W / 3.0, FORMAT_H / 2.0)
RIGHT = (2.0 * FORMAT_W / 3.0, FORMAT_H / 2.0)
CORNER = (24.0, 24.0)
PICKER_TOOLTIP = "To pick on a viewer"
# 8-bit display values: the matte shows near white over a picked object under any view transform,
# and black elsewhere.
LIT_MIN = 100
DARK_MAX = 40
TOL_PX = 2.5

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QPushButton
    from pxr import Gf, Usd, UsdGeom

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, section

    import faulthandler
    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def build_stage(path):
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())
        for name, x in ((LEFT_PRIM, -SPHERE_X), (RIGHT_PRIM, SPHERE_X)):
            sphere = UsdGeom.Sphere.Define(stage, "/World/" + name)
            sphere.CreateRadiusAttr(SPHERE_RADIUS)
            sphere.AddTranslateOp().Set(Gf.Vec3d(x, 0, 0))
        camera = UsdGeom.Camera.Define(stage, "/World/Cam")
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 100.0))
        camera.AddTranslateOp().Set(Gf.Vec3d(0, 0, CAMERA_Z))
        stage.GetRootLayer().Save()

    def make(plugin_id, x, y, props=None):
        node = app.createNode(plugin_id, -1, None, props) if props else app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, *wanted):
        """Sets a choice parameter to the entry whose id matches one of wanted, ignoring case."""
        lowered = [o.lower() for o in options(p)]
        for w in wanted:
            if w.lower() in lowered:
                p.set(lowered.index(w.lower()))
                return True
        return False

    def set_format(settings):
        """The project format and the settings prim's resolution, which USDRender renders at."""
        app.addFormat("m290Crypto %dx%d" % (FORMAT_W, FORMAT_H))
        wanted = "%dx%d" % (FORMAT_W, FORMAT_H)
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "m290Crypto" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = settings.getParam("NatronParamFormatSize")
        require(dims is not None, "the settings node has a format Size parameter")
        dims.set(FORMAT_W, FORMAT_H)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def viewer_gl():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def to_widget(gl, p):
        """The widget position of canonical point p, or None when the viewer has no mapping yet."""
        mapping = gl.property("natronCanonicalToWidget")
        if not mapping or len(mapping) != 4:
            return None
        ox, oy, sx, sy = [float(m) for m in mapping]
        return QPointF(ox + p[0] * sx, oy + p[1] * sy)

    def units_per_pixel(gl):
        mapping = gl.property("natronCanonicalToWidget")
        return 1.0 / abs(float(mapping[2])) if mapping and len(mapping) == 4 and float(mapping[2]) else 1.0

    def screen_value(gl, p):
        """The brightest 8-bit channel on screen at canonical point p, or None off the viewer."""
        pos = to_widget(gl, p)
        if pos is None or not gl.rect().contains(pos.toPoint()):
            return None
        QApplication.processEvents()
        origin = gl.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()
        c = image.pixelColor(pos.toPoint())
        return max(c.red(), c.green(), c.blue())

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), QPointF(widget.mapToGlobal(QPointF(pos).toPoint())),
                                                   button, buttons, modifiers))
        QApplication.processEvents()

    def ctrl_click(widget, pos):
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, Qt.ControlModifier)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)

    def picker_buttons():
        """The visible position-picker buttons, top to bottom in the panel: Pick's row is above Remove's."""
        found = []
        for b in QApplication.allWidgets():
            try:
                if isinstance(b, QPushButton) and b.isCheckable() and b.isVisible() and PICKER_TOOLTIP in (b.toolTip() or ""):
                    found.append((b.mapToGlobal(QPoint(0, 0)).y(), hold(b)))
            except RuntimeError:
                continue
        # allWidgets() comes from a hash set, so its order says nothing about which knob a button belongs to.
        found.sort(key=lambda entry: entry[0])
        return [b for _, b in found]

    def position(node, name):
        p = node.getParam(name)
        return p.getValue(0), p.getValue(1)

    def near(a, b, tol):
        return abs(a[0] - b[0]) <= tol and abs(a[1] - b[1]) <= tol

    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    scene_path = os.path.join(OUT, "m290-scene.usda")
    build_stage(scene_path)

    def steps():
        ok = yield ("until", lambda: bool([w for w in gt.widgets_of("NodeGraph") if w.isVisible()]), STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        gt.close_all_panels()

        section("graph")
        read = make("USDRead", 0, 0)
        settings = make("USDRenderSettings", 0, 100)
        render = make("USDRender", 0, 200)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 400)
        read.getParam("filename").setValue(scene_path)
        require(settings.connectInput(0, read), "connect the USDRead to the USDRenderSettings")
        require(render.connectInput(0, settings), "connect the USDRenderSettings to the USDRender")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(render.getParam("renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
        ok = yield ("until", lambda: settings.getParam("camera") is not None and "/World/Cam" in options(settings.getParam("camera")),
                    POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists /World/Cam")
        choose(settings.getParam("camera"), "/World/Cam")
        set_format(settings)
        custom = settings.getParam("customAOVs")
        require(custom is not None, "the settings node has a Custom AOVs parameter")
        custom.setTable([["color", "raw", "", ""], [CRYPTO_SET + "00", "raw", "", ""]])

        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        crypto = make("Cryptomatte", 0, 300, props)
        require(crypto.connectInput(0, render), "connect the USDRender to the Cryptomatte")
        crypto.getParam("matteOnly").setValue(True)
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, crypto), "the Viewer shows the Cryptomatte")

        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: CRYPTO_SET in options(crypto.getParam("layer")), RENDER_TIMEOUT_S)
        if not ok:
            for node in (render, settings, crypto):
                report("NOTE %s: %s" % (node.getScriptName(), node.getPersistentMessage() or ""))
        require(ok, "the Cryptomatte's Layer menu lists %s once the render's metadata arrives (%r)"
                % (CRYPTO_SET, options(crypto.getParam("layer"))))
        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")
        yield ("sleep", SETTLE_MS)
        require(to_widget(gl, LEFT) is not None and gl.rect().contains(to_widget(gl, LEFT).toPoint())
                and gl.rect().contains(to_widget(gl, RIGHT).toPoint()), "both spheres are inside the viewer")
        check(crypto.getParam("matteList").getValue() == "", "the Matte List starts empty")

        section("pick")
        buttons = picker_buttons()
        require(len(buttons) == 2, "the Cryptomatte panel shows the Pick and Remove picker buttons (%d found)" % len(buttons))
        pick_button, remove_button = buttons
        pick_button.click()
        QApplication.processEvents()
        check(pick_button.isChecked(), "the Pick picker button is on")
        win.activateWindow()
        ctrl_click(gl, to_widget(gl, LEFT))
        tol = TOL_PX * units_per_pixel(gl)
        picked = position(crypto, "pick")
        report("NOTE Pick %r and Remove %r after the click, wanted Pick at %r" % (picked, position(crypto, "remove"), LEFT))
        require(near(picked, LEFT, tol), "Ctrl+click puts Pick under the pointer (%r, wanted %r)" % (picked, LEFT))
        ok = yield ("until", lambda: crypto.getParam("matteList").getValue() != "", POLL_TIMEOUT_S)
        matte_list = crypto.getParam("matteList").getValue()
        report("NOTE Matte List after the pick: %r" % matte_list)
        check(ok and matte_list.endswith(LEFT_PRIM), "the pick puts the left sphere's name in the Matte List (%r)" % matte_list)
        check(remove_button.isChecked() is False, "the Remove picker button stays off")
        pick_button.click()
        QApplication.processEvents()
        check(not pick_button.isChecked(), "the Pick picker button turns off")

        def matte_shown():
            if bool(gl.property("natronViewerStale")):
                return False
            left = screen_value(gl, LEFT)
            return left is not None and left >= LIT_MIN

        ok = yield ("until", matte_shown, RENDER_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        values = {name: screen_value(gl, p) for name, p in (("left", LEFT), ("right", RIGHT), ("corner", CORNER))}
        report("NOTE on-screen matte values %r" % values)
        check(ok and (values["left"] or 0) >= LIT_MIN, "the matte covers the picked left sphere (%r)" % values["left"])
        check(values["right"] is not None and values["right"] <= DARK_MAX, "the matte leaves the right sphere out (%r)" % values["right"])
        check(values["corner"] is not None and values["corner"] <= DARK_MAX, "the matte leaves the background out (%r)" % values["corner"])
        origin = gl.mapToGlobal(QPoint(0, 0))
        path = os.path.join(OUT, "m290-cryptomatte-picked.png")
        saved = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).save(path)
        report(("SHOT " if saved else "NOTE could not save ") + path)
        gt.shot("m290-cryptomatte-window.png")

        section("remove")
        remove_button.click()
        QApplication.processEvents()
        check(remove_button.isChecked(), "the Remove picker button is on")
        win.activateWindow()
        removed_at = (LEFT[0] + 8.0, LEFT[1] - 8.0)
        ctrl_click(gl, to_widget(gl, removed_at))
        ok = yield ("until", lambda: crypto.getParam("matteList").getValue() == "", POLL_TIMEOUT_S)
        check(ok, "Remove on the left sphere empties the Matte List (%r)" % crypto.getParam("matteList").getValue())
        check(near(position(crypto, "pick"), LEFT, tol), "Pick keeps the position it was clicked at (%r)" % (position(crypto, "pick"),))
        remove_button.click()
        QApplication.processEvents()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
