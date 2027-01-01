"""USDRenderGeometrySettings hides a prim from the camera in a progressive Cycles render in the viewer.

Graph: USDRead of Tests/fixtures/scene-geometry-settings.usda (a red ball over a grey ground plane,
lit by a sphere light that casts the ball's shadow and a dim dome) into a USDRenderGeometrySettings
on /World/Ball, into USDRenderSettings (camera /World/Cam, Default Renderer Cycles, adaptive sampling
off so every pass is counted), into USDRender, into Viewer1. If Cycles is not available the run is
skipped after the knob checks (exit 0). In a 1920x1080 window the script:
  - checks the node starts with no setting authored;
  - renders, waits for the samples counter to go away and the viewer to be steady, and shoots the
    viewer with the ball visible;
  - turns the Camera toggle on (authoring the default, visible) and waits for the render to settle
    again;
  - turns Camera off: checks its toggle stays on and no other toggle is, that the samples counter
    comes back below the target (the progressive render restarted), waits for it to converge and
    shoots the viewer with the ball hidden;
  - checks the ball's area of the image changed and, on the fixture, that it went from red to the
    grey of the ground behind it.

With NATRON_SHADER_BALL naming a local shader ball .usda the script reads that file instead, hides
/standard_shader_ball_scene/shader_ball/material_surface and renders through
/standard_shader_ball_scene/camera; the check is then only that the centre of the image changed.
The file is never part of the repository.

Screenshots, one file each: usd_rendergeometrysettings_visible.png and
usd_rendergeometrysettings_hidden.png, with the format's area of the viewer cropped to
*_render.png next to each.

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
RENDER_TIMEOUT_S = 300.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
STEADY_S = 1.0
# Enough passes that a restart is still counting when the next poll sees it.
SAMPLES = 128
CHANGED_MEAN = 0.02
CYCLES_ID = "HdCyclesPlugin"
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")
TOGGLES = ("camera", "shadow", "diffuse", "glossy", "transmission", "volumeScatter", "holdout", "shadowCatcher",
           "motionBlur", "causticsCaster", "causticsReceiver", "doubleSided")
FIXTURE_BALL = "/World/Ball"
FIXTURE_CAMERA = "/World/Cam"
# The ball's pixels as fractions of the 320x180 frame from its top-left corner, inside its outline
# with a margin.
FIXTURE_BALL_AREA = (148 / 320.0, 70 / 180.0, 171 / 320.0, 97 / 180.0)
BALL_ROOT = "/standard_shader_ball_scene"
BALL_SURFACE = BALL_ROOT + "/shader_ball/material_surface"
BALL_CAMERA = BALL_ROOT + "/camera"
CENTRE_AREA = (0.4, 0.4, 0.6, 0.6)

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
        TARGET, CAMERA, AREA = BALL_SURFACE, BALL_CAMERA, CENTRE_AREA
    else:
        FORMAT_W, FORMAT_H = 320, 180
        TARGET, CAMERA, AREA = FIXTURE_BALL, FIXTURE_CAMERA, FIXTURE_BALL_AREA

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

    def choose(p, option_id):
        ids = options(p)
        if option_id not in ids:
            return False
        p.set(ids.index(option_id))
        return True

    app.addFormat("geometrySettings %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = options(project_format)
    project_format.setValue(next((i for i, o in enumerate(format_options) if "geometrySettings" in o),
                                 len(format_options) - 1))

    read = make("USDRead", 0, 0)
    param(read, "filename").setValue(BALL if BALL else os.path.join(FIXTURES, "scene-geometry-settings.usda"))
    geometry = make("USDRenderGeometrySettings", 0, 100)
    settings = make("USDRenderSettings", 0, 200)
    render = make("USDRender", 0, 300)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 420)

    # A child widget's wrapper dies with its parent's.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def overlay():
        w = viewer_gl()
        value = w.property("natronRefinementOverlay") if w is not None else None
        return str(value) if value else ""

    def counter():
        """(count, target) from the viewer's samples counter, or None when it shows none."""
        m = COUNTER.match(overlay())
        return (int(m.group(1)), int(m.group(2))) if m else None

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

    def area_pixels(image):
        x0, y0, x1, y1 = AREA
        w, h = image.width(), image.height()
        for y in range(int(y0 * h), max(int(y1 * h), int(y0 * h) + 1)):
            for x in range(int(x0 * w), max(int(x1 * w), int(x0 * w) + 1)):
                yield image.pixelColor(x, y)

    def area_rgb(image):
        """The mean red, green and blue over AREA of image, 0..1."""
        total = [0, 0, 0]
        count = 0
        for c in area_pixels(image):
            total[0] += c.red()
            total[1] += c.green()
            total[2] += c.blue()
            count += 1
        return tuple(t / (255.0 * count) for t in total) if count else None

    def area_difference(a, b):
        if a is None or b is None or a.size() != b.size():
            return None
        total = count = 0
        for ca, cb in zip(area_pixels(a), area_pixels(b)):
            total += abs(ca.red() - cb.red()) + abs(ca.green() - cb.green()) + abs(ca.blue() - cb.blue())
            count += 3
        return total / (255.0 * count) if count else None

    def converged_viewer():
        """A predicate true once the viewer shows no samples counter, its image is current and the
        format's area has not changed for STEADY_S."""
        seen = []
        since = [0.0]

        def settled():
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")) or counter() is not None:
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

    def authored(name):
        return bool(param(geometry, name + "Authored").get())

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        close_all_panels()

        section("Knobs")
        for name in TOGGLES:
            param(geometry, name)
        check(not any(authored(n) for n in TOGGLES), "USDRenderGeometrySettings starts with no setting authored")
        check(bool(param(geometry, "camera").get()), "Camera starts on")
        param(geometry, "primPattern").setValue(TARGET)
        check(param(geometry, "primPattern").get() == TARGET, "Prim Pattern reads back")

        section("Cycles render")
        require(geometry.connectInput(0, read), "connect USDRenderGeometrySettings to USDRead")
        require(settings.connectInput(0, geometry), "connect USDRenderSettings to USDRenderGeometrySettings")
        ok = yield ("until", lambda: CAMERA in options(param(settings, "camera")), POLL_TIMEOUT_S)
        require(ok, "the Camera menu lists %s (%r)" % (CAMERA, options(param(settings, "camera"))))
        require(choose(param(settings, "camera"), CAMERA), "pick the camera")
        if not choose(param(settings, "defaultRenderer"), CYCLES_ID):
            report("SKIP Cycles is not available in this build (%r)" % (options(param(settings, "defaultRenderer")),))
            return
        param(settings, "cyclesSamples").set(SAMPLES)
        param(settings, "cyclesUseAdaptiveSampling").set(False)
        check(bool(param(render, "progressive").get()), "Progressive starts on")
        require(render.connectInput(0, settings), "connect USDRender to USDRenderSettings")
        require(viewer.connectInput(0, render), "connect the Viewer to USDRender")

        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", converged_viewer(), RENDER_TIMEOUT_S)
        require(ok, "the render with the ball visible converges (%r)" % (overlay(),))
        yield ("sleep", SETTLE_MS)
        visible = save_viewer("usd_rendergeometrysettings_visible")
        require(visible is not None, "the viewer's format area can be read from the screen")

        section("Camera toggle")
        param(geometry, "cameraAuthored").set(True)
        check(authored("camera") and bool(param(geometry, "camera").get()), "the Camera toggle authors visible")
        ok = yield ("until", converged_viewer(), RENDER_TIMEOUT_S)
        require(ok, "the render with visible authored converges (%r)" % (overlay(),))

        section("Camera off")
        param(geometry, "camera").set(False)
        check(authored("camera"), "Camera off keeps its toggle on, so false is authored")
        check(not any(authored(n) for n in TOGGLES if n != "camera"), "no other setting is authored")
        ok = yield ("until", lambda: counter() is not None and counter()[0] < counter()[1], POLL_TIMEOUT_S)
        check(ok, "turning Camera off restarts the progressive render (%r)" % (overlay(),))
        ok = yield ("until", converged_viewer(), RENDER_TIMEOUT_S)
        require(ok, "the render with the ball hidden converges (%r)" % (overlay(),))
        yield ("sleep", SETTLE_MS)
        hidden = save_viewer("usd_rendergeometrysettings_hidden")
        require(hidden is not None, "the viewer's format area can be read from the screen again")

        section("Ball area")
        changed = area_difference(visible, hidden)
        before, after = area_rgb(visible), area_rgb(hidden)
        report("NOTE ball area mean colour %r visible, %r hidden, mean difference %r" % (before, after, changed))
        check(changed is not None and changed > CHANGED_MEAN, "the ball's area changes when it is hidden")
        if not BALL:
            check(before is not None and before[0] > 2.0 * before[1], "the visible ball is red")
            check(after is not None and after[1] > 0.7 * after[0], "the hidden ball shows the grey ground behind it")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
