"""A MaterialX material renders in the MoonRay viewer and a stage edit of its parameter updates the render.

Graph: USDRead of a stage that references a .mtlx (standard_surface, red base colour) and binds it
to a sphere under a white dome, into a USDSetAttribute, into Viewer1. If the view's Renderer submenu
has no available MoonRay entry the run is skipped (exit 0). Then it:
  - picks MoonRay, sets a small Max Samples and waits for the render to converge;
  - checks the sphere reads red on screen (the magenta fallback would not);
  - points the USDSetAttribute at the shader's base_color input and gives it a blue value, waits for
    the render to restart and converge again, and checks the sphere now reads blue.

The files are written under $NATRON_GUI_TEST_OUT/scene_mtlx_moonray. Run through
Tests/gui/run-gui-test.sh. Screenshots (scene_mtlx_moonray_red.png, scene_mtlx_moonray_blue.png)
and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
REFINE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
MOONRAY_ID = "HdMoonrayRendererPlugin"
CAPPED_SAMPLES = 8
PATCH = 6

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def DomeLight "Fill"
    {
        float inputs:intensity = 1
    }
    def Sphere "Ball" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double radius = 1.5
        rel material:binding = </MaterialX/Materials/Mat>
    }
}

def Scope "MaterialX" (
    references = @./material.mtlx@</MaterialX>
)
{
}
"""

MATERIAL = """<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <standard_surface name="Surface" type="surfaceshader">
    <input name="base_color" type="color3" value="%s" />
    <input name="specular_roughness" type="float" value="0.6" />
  </standard_surface>
  <surfacematerial name="Mat" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="Surface" />
  </surfacematerial>
</materialx>
"""


RED = "0.8, 0.1, 0.1"
SHADER_PRIM = "/MaterialX/Materials/Mat/Surface"

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    work_dir = os.path.realpath(os.path.join(OUT, "scene_mtlx_moonray"))
    os.makedirs(work_dir, exist_ok=True)
    stage_path = os.path.join(work_dir, "stage.usda")
    material_path = os.path.join(work_dir, "material.mtlx")
    with open(stage_path, "w") as f:
        f.write(STAGE)

    def write_material(base_color):
        with open(material_path, "w") as f:
            f.write(MATERIAL % base_color)

    write_material(RED)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(stage_path)
    edit = app.createNode("USDSetAttribute")
    require(edit is not None, "create USDSetAttribute", plugin_problem("USDSetAttribute"))
    require(edit.connectInput(0, usd), "connect the USDSetAttribute to the USDRead")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def num(name, default=-1):
        value = prop(name)
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def popup():
        return QApplication.activePopupWidget()

    def post_context_menu(v, state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, post)

    def close_menus():
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()

    def open_renderer_submenu(state):
        """Steps that post the view's context menu and open its Renderer submenu; returns the
        submenu, or None."""
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            hold(guis[0]).activateWindow()
        QApplication.processEvents()
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        menu = popup()
        hold(menu)
        action = None
        for a in menu.actions():
            if a.text().replace("&", "") == "Renderer" and a.menu() is not None:
                action = a
        if action is None:
            return None
        hold(action)
        sub = action.menu()
        hold(sub)
        menu.setActiveAction(action)
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        return sub

    def finish_menu(state):
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

    def sphere_colour():
        """The mean screen colour of a small patch at the centre of the view."""
        v = view()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        centre = v.mapToGlobal(v.rect().center())
        total = [0, 0, 0]
        for dy in range(-PATCH, PATCH + 1):
            for dx in range(-PATCH, PATCH + 1):
                c = image.pixelColor(centre.x() + dx, centre.y() + dy)
                total[0] += c.red()
                total[1] += c.green()
                total[2] += c.blue()
        n = (2 * PATCH + 1) ** 2
        return tuple(t / n for t in total)

    def converged():
        return bool(prop("natronSceneRefineConverged")) and num("natronSceneSamples") == CAPPED_SAMPLES \
            and num("natronSceneDrawnSamples") == CAPPED_SAMPLES

    def steps():
        require(viewer.connectInput(0, edit), "connect the Viewer to the USDSetAttribute")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))

        section("viewer")
        state = {}
        sub = yield from open_renderer_submenu(state)
        require(sub is not None, "the context menu has a Renderer submenu")
        labels = [a.text().replace("&", "") for a in sub.actions() if not a.isSeparator()]
        moonray = [a for a in sub.actions() if a.text().replace("&", "").startswith("MoonRay")]
        if not moonray or not moonray[0].isEnabled() or "unavailable" in moonray[0].text():
            yield from finish_menu(state)
            report("SKIP MoonRay is not available in this build (%r)" % (labels,))
            return
        moonray[0].trigger()
        yield from finish_menu(state)
        ok = yield ("until", lambda: prop("natronSceneRenderer") == MOONRAY_ID, POLL_TIMEOUT_S)
        require(ok, "picking MoonRay switches the view (%r)" % (prop("natronSceneRenderer"),))
        viewer.getParam("maxSamples").set(CAPPED_SAMPLES)
        ok = yield ("until", converged, REFINE_TIMEOUT_S)
        require(ok, "MoonRay converges at Max Samples (samples %r, drawn %r)"
                % (num("natronSceneSamples"), num("natronSceneDrawnSamples")))
        yield ("sleep", SETTLE_MS)
        red = sphere_colour()
        shot("scene_mtlx_moonray_red.png")
        check(red[0] > red[2] + 40, "the red material reads red on the sphere (rgb %.0f %.0f %.0f)" % red)

        section("stage edit")
        restarts = num("natronSceneRestartCount")
        edit.getParam("primPattern").setValue(SHADER_PRIM)
        edit.getParam("attributeName").setValue("inputs:base_color")
        options = [str(o) for o in edit.getParam("valueType").getOptions()]
        require("color3f" in options, "the Value Type menu offers color3f")
        edit.getParam("valueType").set(options.index("color3f"))
        ok = yield ("until", lambda: edit.getParam("value") is not None, POLL_TIMEOUT_S)
        require(ok, "the color3f type builds a value knob")
        edit.getParam("value").set(0.1, 0.1, 0.8, 1.0)
        ok = yield ("until", lambda: num("natronSceneRestartCount") > restarts, POLL_TIMEOUT_S)
        check(ok, "editing base_color through the stage restarts the MoonRay render (restarts %r -> %r)"
              % (restarts, num("natronSceneRestartCount")))
        ok = yield ("until", converged, REFINE_TIMEOUT_S)
        check(ok, "the render converges again (samples %r, drawn %r)" % (num("natronSceneSamples"), num("natronSceneDrawnSamples")))
        yield ("sleep", SETTLE_MS)
        blue = sphere_colour()
        shot("scene_mtlx_moonray_blue.png")
        check(blue[2] > blue[0] + 40, "the edited material reads blue on the sphere (rgb %.0f %.0f %.0f)" % blue)
        check(sum(abs(a - b) for a, b in zip(red, blue)) > 60,
              "the viewer pixels changed with the edit (%.0f %.0f %.0f -> %.0f %.0f %.0f)" % (red + blue))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
