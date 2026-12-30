"""USDMaterialSettings authors MoonRay material settings that reach a USDRender MoonRay render.

Graph: USDRead of Tests/fixtures/scene-material-settings.usda into a USDMaterialSettings on the
glass materials (Casts Caustics on, Material Label), into a second one on /World/Materials/OverlapRed
(Priority 2), into USDRender with its Renderer on MoonRay, into Viewer1. Python has no read of a
node's output stage, so the authored config:moonray:* attributes are checked through the knobs that
author them (value and Authored toggle), not on the stage. In a 1920x1080 window the script:
  - checks no toggle is on before an edit, and that editing a value turns its own toggle on and no
    other;
  - opens the first node's panel and shoots it;
  - renders with MoonRay (a build without it reports SKIP after the knob checks), waits for the
    viewer's image to be current and steady, and shoots the viewer with Casts Caustics on;
  - turns Casts Caustics off (its toggle stays on, so false is authored), waits again, shoots the
    viewer again and reports how far the two renders differ.

With NATRON_SHADER_BALL naming a local shader ball .usda the script reads that file instead, applies
the settings to the material bound to /standard_shader_ball_scene/shader_ball/material_surface, and
renders through /standard_shader_ball_scene/camera with a USDRenderSettings node. The file is never
part of the repository.

Screenshots, one file each: scene_material_settings_moonray_panel.png,
scene_material_settings_moonray_caustics_on.png and scene_material_settings_moonray_caustics_off.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
STEADY_S = 1.0
LIT_SUM = 12
MOONRAY_ID = "HdMoonrayRendererPlugin"
BALL_ROOT = "/standard_shader_ball_scene"
BALL_SURFACE = BALL_ROOT + "/shader_ball/material_surface"
BALL_CAMERA = BALL_ROOT + "/camera"
MATERIALS = "/World/Materials/"
GLASS = " ".join(MATERIALS + n for n in ("CausticGlass", "OverlapRed", "OverlapBlue"))
RED = MATERIALS + "OverlapRed"
LABEL = "glass"
PRIORITY = 2

BALL = os.environ.get("NATRON_SHADER_BALL", "")

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import (FIXTURES, OUT, check, close_all_panels, finish, plugin_problem, report, require, run,
                         section, shot, viewer_up, widgets_of)

    if BALL:
        require(os.path.isfile(BALL), "NATRON_SHADER_BALL names a file")
        FORMAT_W, FORMAT_H = 640, 360
    else:
        FORMAT_W, FORMAT_H = 320, 180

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

    def bound_material(path):
        """The material the ball file binds to the prim at path, or None."""
        with open(BALL, "r", errors="replace") as f:
            text = f.read()
        name = path.rsplit("/", 1)[1]
        start = re.search(r'def \w+ "%s"' % re.escape(name), text)
        if start is None:
            return None
        found = re.search(r"rel material:binding(?::\w+)?\s*=\s*<([^>]+)>", text[start.end():])
        return found.group(1) if found else None

    app.addFormat("materialSettings %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = options(project_format)
    project_format.setValue(next((i for i, o in enumerate(format_options) if "materialSettings" in o),
                                 len(format_options) - 1))

    read = make("USDRead", 0, 0)
    param(read, "filename").setValue(BALL if BALL else os.path.join(FIXTURES, "scene-material-settings.usda"))
    glass = make("USDMaterialSettings", 0, 100)
    priority = None if BALL else make("USDMaterialSettings", 0, 200)
    settings = make("USDRenderSettings", 0, 300) if BALL else None
    render = make("USDRender", 0, 400)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 400)

    # A child widget's wrapper dies with its parent's.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def node_panel(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                return hold(panel)
        return None

    def open_panel(node):
        # showSelectedNodeSettingsPanel does nothing unless node is the only selected node.
        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is not None:
                QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def format_crop():
        """The project format's area of the viewer, from the screen, 3 px inside its frame."""
        v = viewer_gl()
        mapping = v.property("natronCanonicalToWidget") if v is not None else None
        if not mapping or len(mapping) != 4:
            return None
        ox, oy, sx, sy = [float(m) for m in mapping]
        xs = sorted((ox, ox + FORMAT_W * sx))
        ys = sorted((oy, oy + FORMAT_H * sy))
        x0, y0 = int(round(xs[0])) + 3, int(round(ys[0])) + 3
        w, h = int(round(xs[1])) - 3 - x0, int(round(ys[1])) - 3 - y0
        if w < 16 or h < 16:
            return None
        QApplication.processEvents()
        origin = v.mapToGlobal(v.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(origin.x() + x0, origin.y() + y0, w, h)

    def signature(image):
        return tuple(image.pixel(x, y) for y in range(0, image.height(), 4) for x in range(0, image.width(), 4))

    def lit_fraction(image):
        lit = total = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                total += 1
                lit += 1 if c.red() + c.green() + c.blue() > LIT_SUM else 0
        return lit / total if total else 0.0

    def mean_difference(a, b):
        if a is None or b is None or a.size() != b.size():
            return None
        total = count = 0
        for y in range(0, a.height(), 2):
            for x in range(0, a.width(), 2):
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                total += abs(ca.red() - cb.red()) + abs(ca.green() - cb.green()) + abs(ca.blue() - cb.blue())
                count += 3
        return total / (255.0 * count) if count else None

    def steady_viewer():
        """A predicate true once the viewer's image is current and the format's area has not changed
        for STEADY_S."""
        seen = []
        since = [0.0]

        def settled():
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")):
                del seen[:]
                return False
            image = format_crop()
            if image is None:
                return False
            sig = signature(image)
            if not seen or seen[-1] != sig:
                del seen[:]
                seen.append(sig)
                since[0] = time.time()
            return time.time() - since[0] >= STEADY_S

        return settled

    def save_viewer(name):
        shot(name + ".png")
        image = format_crop()
        if image is not None:
            path = os.path.join(OUT, name + "_render.png")
            image.save(path)
            report("SHOT " + path)
        return image

    def authored(node, name):
        return bool(param(node, name + "Authored").get())

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)

        section("Knobs")
        pattern = GLASS
        if BALL:
            material = bound_material(BALL_SURFACE)
            report("NOTE the ball's bound material is %r" % (material,))
            require(material is not None, "%s has a material binding in the ball file" % BALL_SURFACE)
            pattern = material
        for node in [n for n in (glass, priority) if n is not None]:
            for name in ("materialPattern", "castsCaustics", "castsCausticsAuthored", "priority",
                         "priorityAuthored", "materialLabel", "materialLabelAuthored"):
                param(node, name)
            check(not any(authored(node, n) for n in ("castsCaustics", "priority", "materialLabel")),
                  "%s starts with no setting authored" % node.getScriptName())

        param(glass, "materialPattern").setValue(pattern)
        param(glass, "castsCaustics").setValue(True)
        param(glass, "materialLabel").setValue(LABEL)
        if BALL:
            param(glass, "priority").setValue(PRIORITY)
        else:
            param(priority, "materialPattern").setValue(RED)
            param(priority, "priority").setValue(PRIORITY)

        check(authored(glass, "castsCaustics"), "editing Casts Caustics turns its toggle on")
        check(authored(glass, "materialLabel"), "editing Material Label turns its toggle on")
        check(param(glass, "castsCaustics").get() is True, "Casts Caustics is on")
        check(str(param(glass, "materialLabel").get()) == LABEL, "Material Label is %r" % LABEL)
        holder = glass if BALL else priority
        check(authored(holder, "priority"), "editing Priority turns its toggle on")
        check(int(param(holder, "priority").get()) == PRIORITY, "Priority is %d" % PRIORITY)
        if not BALL:
            check(not authored(glass, "priority"), "the glass node's Priority toggle is still off")
            check(not authored(priority, "castsCaustics") and not authored(priority, "materialLabel"),
                  "the Priority node authors nothing else")
        check(param(glass, "materialPattern").get() == pattern, "Material Pattern reads back")

        section("Panel")
        opened = yield from open_panel(glass)
        check(opened, "the USDMaterialSettings panel opens")
        yield ("sleep", SETTLE_MS)
        shot("scene_material_settings_moonray_panel.png")
        close_all_panels()

        section("MoonRay render")
        renderer = param(render, "renderer")
        ids = options(renderer)
        if MOONRAY_ID not in ids:
            report("SKIP MoonRay is not available in this build (%r)" % (ids,))
            return
        renderer.set(ids.index(MOONRAY_ID))

        last = glass
        if priority is not None:
            require(priority.connectInput(0, glass), "connect the Priority node to the first")
            last = priority
        require(glass.connectInput(0, read), "connect the first node to USDRead")
        if settings is not None:
            require(settings.connectInput(0, last), "connect USDRenderSettings to the settings nodes")
            last = settings
            ok = yield ("until", lambda: BALL_CAMERA in options(settings.getParam("camera")), POLL_TIMEOUT_S)
            require(ok, "the Camera menu lists %s (%r)" % (BALL_CAMERA, options(settings.getParam("camera"))))
            cameras = options(settings.getParam("camera"))
            settings.getParam("camera").set(cameras.index(BALL_CAMERA))
        require(render.connectInput(0, last), "connect USDRender to the graph")
        require(viewer.connectInput(0, render), "connect the Viewer to USDRender")

        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", steady_viewer(), RENDER_TIMEOUT_S)
        require(ok, "the MoonRay render with Casts Caustics on settles")
        yield ("sleep", SETTLE_MS)
        on_image = save_viewer("scene_material_settings_moonray_caustics_on")
        check(on_image is not None and lit_fraction(on_image) > 0.05, "the render shows lit pixels")

        param(glass, "castsCaustics").setValue(False)
        check(authored(glass, "castsCaustics"), "Casts Caustics off keeps its toggle on, so false is authored")
        ok = yield ("until", steady_viewer(), RENDER_TIMEOUT_S)
        check(ok, "the MoonRay render with Casts Caustics off settles")
        yield ("sleep", SETTLE_MS)
        off_image = save_viewer("scene_material_settings_moonray_caustics_off")
        report("NOTE mean difference between the caustics on and off renders: %r" % (mean_difference(on_image, off_image),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
