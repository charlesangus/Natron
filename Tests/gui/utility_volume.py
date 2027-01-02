"""A light shaft through a USDFogBox, rendered by Natron Utility into the viewer.

Scene: a stage the script writes holds a camera looking down -Z at the origin, a spot light at y = 6 shining straight
down, and a horizontal card at y = 3 with a square hole in its middle, above the haze and out of the camera's view.
Graph: that stage's USDRead and a USDFogBox (Size 6 x 4 x 2, Density 0.5, at the origin) into a USDMerge, into
USDRenderSettings (Default Renderer Natron Utility, Device CPU, Render Mode Ray) into a USDRender (Renderer Natron
Utility, Headlight off) into Viewer1. The hole lets a shaft about 3 units wide down the middle of the box; the card
shadows the haze to either side.

In a 1920x1080 window at scale 1 it checks that:
  - the viewer shows a rendered frame whose centre, in the shaft, is lit;
  - the centre is brighter than a point in the card's shadow, left of the shaft;
  - setting the Fog Box's Density to 2 re-renders and changes the shaft's pixel.
It saves utility-volume-shaft.png and utility-volume-shaft-dense.png (the viewer), utility-volume-fog-box-panel.png
(the USDFogBox panel) and utility-volume-render-settings-panel.png (the settings' Natron Utility tab) in the output
directory.

Usage (see Tests/gui/run-gui-test.sh for the Xvfb setup):
    GUI_TEST_TIMEOUT=300 Tests/gui/run-gui-test.sh Tests/gui/utility_volume.py build/release/App/Natron
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 180.0
WATCHDOG_S = 280
SETTLE_MS = 500
PANEL_SETTLE_MS = 700
# How long the viewer's image must hold still before a render counts as finished.
STABLE_S = 1.0
UTILITY_ID = "HdNatronUtilityRendererPlugin"
FORMAT_W = 640
FORMAT_H = 360
FOG_SIZE = (6.0, 4.0, 2.0)
FOG_DENSITY = 0.5
# Denser haze dims the light on its way down from the box's top far more than it adds scattering, so the
# shaft's pixel changes clearly; a density near 0.5 from below would land on about the same brightness.
DENSE_FOG_DENSITY = 2.0
# Format pixels: the shaft down the middle, and a point in the card's shadow, about 2.3 units left of it on
# the box's near face, well outside the shaft's 1.5.
SHAFT_AT = (FORMAT_W / 2.0, FORMAT_H / 2.0)
SHADOW_AT = (FORMAT_W * 0.15, FORMAT_H / 2.0)
LIT_MIN = 40
BRIGHTER_BY = 20
CHANGED_BY = 12

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    metersPerUnit = 1
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 50
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "Card"
    {
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4, 4, 4, 4]
        int[] faceVertexIndices = [0, 1, 5, 4, 1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7]
        point3f[] points = [(-5, 3, -5), (5, 3, -5), (5, 3, 5), (-5, 3, 5), (-0.75, 3, -0.75), (0.75, 3, -0.75), (0.75, 3, 0.75), (-0.75, 3, 0.75)]
        float3[] extent = [(-5, 3, -5), (5, 3, 5)]
    }

    def SphereLight "Spot" (
        prepend apiSchemas = ["ShapingAPI"]
    )
    {
        float inputs:intensity = 20000
        float inputs:radius = 0.1
        float inputs:shaping:cone:angle = 25
        double3 xformOp:translate = (0, 6, 0)
        float3 xformOp:rotateXYZ = (-90, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateXYZ"]
    }
}
"""

try:
    from PySide6.QtCore import QMetaObject, QPoint, QPointF, QRect, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QTabBar

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, section, shot

    import faulthandler
    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    stage_path = os.path.join(OUT, "utility-volume-scene.usda")
    with open(stage_path, "w") as f:
        f.write(STAGE)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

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

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def viewer_gl():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def grab(gl):
        QApplication.processEvents()
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def to_widget(gl, p):
        mapping = gl.property("natronCanonicalToWidget")
        if not mapping or len(mapping) != 4:
            return None
        ox, oy, sx, sy = [float(m) for m in mapping]
        return QPointF(ox + p[0] * sx, oy + p[1] * sy)

    def brightness(gl, image, at):
        """The brightest channel of the viewer's pixel at format point at, or None off the widget."""
        pos = to_widget(gl, at)
        if pos is None or not gl.rect().contains(pos.toPoint()):
            return None
        c = image.pixelColor(int(pos.x()), int(pos.y()))
        return max(c.red(), c.green(), c.blue())

    def fit_viewer(gl):
        QTest.keyClick(gl, Qt.Key_F)
        QApplication.processEvents()

    def save_viewer(gl, name):
        """Saves the viewer cropped to the rendered image, with a small margin."""
        path = os.path.join(OUT, name)
        image = grab(gl)
        corners = [to_widget(gl, c) for c in ((0, 0), (FORMAT_W, FORMAT_H))]
        if all(c is not None for c in corners):
            margin = 12
            left = int(min(c.x() for c in corners)) - margin
            top = int(min(c.y() for c in corners)) - margin
            right = int(max(c.x() for c in corners)) + margin
            bottom = int(max(c.y() for c in corners)) + margin
            crop = QRect(QPoint(left, top), QPoint(right, bottom)).intersected(image.rect())
            if crop.isValid():
                image = image.copy(crop)
        saved = image.save(path)
        report(("SHOT " if saved else "NOTE could not save ") + path)

    def panel_of(node):
        # A docked panel has no window title; its name field holds the node's label.
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return hold(panel)
            except RuntimeError:
                continue
        return None

    def open_panel(node, tab=None):
        """Steps that open node's panel, on its tab whose text holds tab when given; returns whether it opened.
        showSelectedNodeSettingsPanel does nothing unless the node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            app.selectNode(node, True)
            QApplication.processEvents()
            graphs = [g for g in gt.widgets_of("NodeGraph")]
            views = [g for g in graphs if g.isVisible()] or graphs
            invoked = bool(views) and QMetaObject.invokeMethod(views[0], "showSelectedNodeSettingsPanel")
            if not invoked:
                report("NOTE showSelectedNodeSettingsPanel was not invoked (attempt %d)" % (attempt + 1))
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                if tab is not None:
                    for bar in panel_of(node).findChildren(QTabBar):
                        for i in range(bar.count()):
                            if tab.lower() in bar.tabText(i).lower():
                                bar.setCurrentIndex(i)
                yield ("sleep", PANEL_SETTLE_MS)
                return True
        return False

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
        fog = make("USDFogBox", 200, 0)
        merge = make("USDMerge", 0, 100)
        settings = make("USDRenderSettings", 0, 200)
        render = make("USDRender", 0, 300)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 400)
        param(read, "filename").setValue(stage_path)
        param(fog, "size").set(*FOG_SIZE)
        density = param(fog, "density")
        density.setValue(FOG_DENSITY)
        require(merge.connectInput(0, read), "connect the USDRead into the USDMerge")
        require(merge.connectInput(1, fog), "connect the USDFogBox into the USDMerge")
        require(settings.connectInput(0, merge), "connect the USDMerge to the USDRenderSettings")
        require(render.connectInput(0, settings), "connect the USDRenderSettings to the USDRender")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(param(render, "renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
        # The headlight would light the whole box evenly and drown the shaft.
        param(render, "headlight").setValue(False)

        ok = yield ("until", lambda: settings.getParam("camera") is not None
                    and "/World/Cam" in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists the camera")
        choose(settings.getParam("camera"), "/World/Cam")

        app.addFormat("utilityVolume %dx%d" % (FORMAT_W, FORMAT_H))
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            index = next((i for i, o in enumerate(options(fmt)) if "utilityVolume" in o), None)
            if index is not None:
                fmt.setValue(index)
        param(settings, "NatronParamFormatSize").set(FORMAT_W, FORMAT_H)

        def utility_knob(suffix):
            for p in settings.getParams():
                name = str(p.getScriptName())
                if name.lower().startswith("natronutility") and name.endswith(suffix):
                    return p
            require(False, "the Natron Utility settings have a %s parameter" % suffix)

        # Raster mode marches volumes unlit, so only Ray draws the shaft.
        require(choose(utility_knob("RenderMode"), "Ray"), "Render Mode is Ray")
        require(choose(utility_knob("Device"), "CPU"), "the Device menu lists CPU")
        utility_knob("PixelSamples").set(1)
        step_rate = utility_knob("VolumeStepRate")
        check(str(step_rate.getLabel()) == "Volume Step Rate", "the Volume Step Rate label matches its script name (%r)"
              % step_rate.getLabel())
        dome_ambient = utility_knob("VolumeDomeAmbient")
        check(str(dome_ambient.getLabel()) == "Volume Dome Ambient",
              "the Volume Dome Ambient label matches its script name (%r)" % dome_ambient.getLabel())

        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "the Viewer shows the USDRender")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")

        def stale_transitions():
            return int(gl.property("natronViewerStaleTransitions") or 0)

        def rendered_since(transitions_before, lit_shaft):
            """True once the viewer has gone stale after transitions_before (any, when None), is current again, with
            the shaft lit when lit_shaft, and two grabs STABLE_S apart match, so the image is one rendered after the
            edit."""
            last = {"image": None, "since": 0.0}

            def predicate():
                if transitions_before is not None and stale_transitions() <= transitions_before:
                    return False
                if bool(gl.property("natronViewerStale")):
                    return False
                image = grab(gl)
                shaft = brightness(gl, image, SHAFT_AT)
                if shaft is None or (lit_shaft and shaft < LIT_MIN):
                    last["image"] = None
                    return False
                now = time.monotonic()
                if last["image"] is not None and image == last["image"]:
                    return now - last["since"] >= STABLE_S
                last["image"] = image
                last["since"] = now
                return False

            return predicate

        section("shaft")
        yield ("sleep", SETTLE_MS)
        fit_viewer(gl)
        ok = yield ("until", rendered_since(None, True), RENDER_TIMEOUT_S)
        fit_viewer(gl)
        yield ("sleep", SETTLE_MS)
        image = grab(gl)
        shaft = brightness(gl, image, SHAFT_AT)
        shadow = brightness(gl, image, SHADOW_AT)
        save_viewer(gl, "utility-volume-shaft.png")
        report("NOTE shaft %r, card shadow %r; node message %r" % (shaft, shadow, str(render.getPersistentMessage() or "")))
        require(ok, "the viewer shows the fog box with a lit shaft (centre %r)" % shaft)
        require(shadow is not None, "the card's shadow point is on the viewer")
        check(shaft >= shadow + BRIGHTER_BY, "the shaft is brighter than the haze in the card's shadow (%d, %d)" % (shaft, shadow))

        section("density")
        transitions = stale_transitions()
        density.setValue(DENSE_FOG_DENSITY)
        ok = yield ("until", rendered_since(transitions, False), RENDER_TIMEOUT_S)
        fit_viewer(gl)
        yield ("sleep", SETTLE_MS)
        dense = brightness(gl, grab(gl), SHAFT_AT)
        save_viewer(gl, "utility-volume-shaft-dense.png")
        report("NOTE shaft at Density %g: %r, at %g: %r" % (FOG_DENSITY, shaft, DENSE_FOG_DENSITY, dense))
        check(ok, "the viewer re-renders after the Density change")
        check(dense is not None and abs(dense - shaft) >= CHANGED_BY,
              "the Density change changes the shaft (%r -> %r)" % (shaft, dense))
        density.setValue(FOG_DENSITY)

        section("panels")
        opened = yield from open_panel(fog)
        check(opened, "open the USDFogBox panel")
        if opened:
            shot("utility-volume-fog-box-panel.png")
        opened = yield from open_panel(settings, "natron utility")
        check(opened, "open the USDRenderSettings panel")
        if opened:
            shot("utility-volume-render-settings-panel.png")
        gt.close_all_panels()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
