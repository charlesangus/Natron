"""GUI test: points drawn by the Natron Utility renderer, through Point Shape and Point Blend.

Checks, for a particle solver's points:
- in the Ray mode, every Point Shape x Point Blend draws something; in the Raster mode, all but the additive Sphere and
  Pixel;
- Sphere covers about what Disc does, and Pixel far less;
- Additive is brighter than Opaque, which a light shades;
- Raster covers about what Ray does;
- an open camera shutter smears the moving points over more pixels than a closed one;
- the viewer, blanked beforehand, shows some of them.
And that a GeoScatter's points draw as discs and, far smaller, as pixels, in the Ray mode.

Where the renderer cannot rasterize, the Raster checks are skipped, and the script fails if NATRON_TEST_REQUIRE_GPU is
set.

Usage: GUI_TEST_TIMEOUT=600 Tests/gui/run-gui-test.sh Tests/gui/m852_utility_points.py
"""

import os
import sys
import time
import traceback
from array import array

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

UTILITY_ID = "HdNatronUtilityRendererPlugin"
FALLBACK_TEXT = "Render Mode is Raster, but"
POLL_TIMEOUT_S = 30.0
VIEWER_TIMEOUT_S = 30.0
FORCE_EVERY_S = 10.0
STEADY_S = 0.75
SETTLE_MS = 500
SIZE = (480, 270)
FRAME = 12
PIXEL_SAMPLES = 3
RASTER_SAMPLES = 8
SHAPES = ("Disc", "Sphere", "Pixel")
BLENDS = ("Opaque", "Additive")
EVERY_CELL = tuple((shape, blend) for blend in BLENDS for shape in SHAPES)
RASTER_CELLS = (("Disc", "Opaque"), ("Sphere", "Opaque"), ("Pixel", "Opaque"), ("Disc", "Additive"))
SCATTER_CELLS = (("Disc", "Opaque"), ("Pixel", "Opaque"))
# GeoPrimitive's Type, GeoKernel's Run Over.
SHAPE_GRID = 1
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
RUN_OVER_POINTS = 0
PAIR_KIND = "ParticleSolver"
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
# Red, so the viewer's grey overlays are told apart from the points.
GRAVITY = "v@force = {0, -9.8, 0}; f@pscale = 0.08; v@Cd = {1, 0.3, 0.1};"
SCATTER_LOOK = "f@pscale = 0.1; v@Cd = {1, 0.3, 0.1};"
SCATTER_COUNT = 40
LIT_VALUE = 0.03
MIN_LIT = 20
SAME_COVERAGE = 0.35
PIXEL_SHARE = 0.6
BLUR_GROWTH = 1.1
VIEWER_COLOURED = 30
MIN_VIEWER_PIXELS = 20
VIEWER_ROW_STEP = 2

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 24
        float horizontalAperture = 36
        float verticalAperture = 20.25
        float2 clippingRange = (0.1, 200)
        double shutter:open = %g
        double shutter:close = %g
        double3 xformOp:translate = (0, 1.2, 8)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DistantLight "Key"
    {
        float inputs:intensity = 1
        float inputs:angle = 0
        float3 xformOp:rotateXYZ = (-20, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
}
"""

try:
    from PySide6.QtGui import QGuiApplication, QImage

    from guitest import OUT, check, close_all_panels, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    stages = {}
    for name, shutter in (("sharp", (0.0, 0.0)), ("blurred", (-0.5, 0.5))):
        stages[name] = os.path.join(work_dir, "m852-%s.usda" % name)
        with open(stages[name], "w") as f:
            f.write(STAGE % shutter)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def connect(node, index, source):
        require(node.connectInput(index, source), "connect %s into %s" % (source.getScriptName(), node.getScriptName()))

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, *wanted):
        lowered = [o.lower() for o in options(p)]
        for w in wanted:
            if w.lower() in lowered:
                p.set(lowered.index(w.lower()))
                return True
        return False

    app.getProjectParam("frameRange").set(1, FRAME + 4)

    grid = make("GeoPrimitive", 400, 0)
    param(grid, "type").setValue(SHAPE_GRID)
    empty = make("GeoPrimitive", 0, 0)
    param(empty, "type").setValue(SHAPE_CUBE)
    clear = make("GeoKernel", 0, 100)
    connect(clear, 0, empty)
    param(clear, "runOver").setValue(RUN_OVER_POINTS)
    param(clear, "snippet").setValue(EMPTY_STREAM)
    pair = app.createLoopPair(PAIR_KIND, None, grid)
    require(len(pair) == 3, "createLoopPair(%r) returns the begin, the end and the emitter (%d)" % (PAIR_KIND, len(pair)))
    begin, end, emitter = pair
    begin.setPosition(0, 200)
    emitter.setPosition(0, 300)
    end.setPosition(0, 500)
    connect(begin, 0, clear)
    param(emitter, "birthRate").setValue(80.0)
    param(emitter, "life").setValue(2.0)
    param(emitter, "lifeVariance").setValue(0.0)
    param(emitter, "initialVelocity").set(0.0, 6.0, 0.0)
    param(emitter, "velocityVariance").set(2.0, 1.0, 1.0)
    gravity = make("GeoKernel", 0, 400)
    connect(gravity, 0, emitter)
    param(gravity, "runOver").setValue(RUN_OVER_POINTS)
    param(gravity, "snippet").setValue(GRAVITY)
    end.disconnectInput(0)
    connect(end, 0, gravity)

    ball = make("GeoPrimitive", 800, 0)
    param(ball, "type").setValue(SHAPE_SPHERE)
    lifted = make("GeoTransform", 800, 100)
    connect(lifted, 0, ball)
    param(lifted, "translate").set(0.0, 1.2, 0.0)
    scatter = make("GeoScatter", 800, 200)
    connect(scatter, 0, lifted)
    param(scatter, "generate").setValue(0)
    param(scatter, "relaxPoints").setValue(False)
    param(scatter, "totalCount").setValue(SCATTER_COUNT)
    look = make("GeoKernel", 800, 300)
    connect(look, 0, scatter)
    param(look, "runOver").setValue(RUN_OVER_POINTS)
    param(look, "snippet").setValue(SCATTER_LOOK)

    read = make("USDRead", 200, 500)
    to_usd = make("GeoToUSD", 0, 600)
    connect(to_usd, 1, read)
    settings = make("USDRenderSettings", 0, 700)
    connect(settings, 0, to_usd)
    render = make("USDRender", 0, 800)
    connect(render, 0, settings)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 900)

    def utility_knob(suffix):
        for p in settings.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        require(False, "the Natron Utility settings have a %s parameter" % suffix)

    def read_pfm(path):
        """(lit pixels, the sum of every value) of a .pfm, or None where it is not one."""
        with open(path, "rb") as f:
            data = f.read()
        fields = []
        pos = 0
        while len(fields) < 4:
            while data[pos:pos + 1].isspace():
                pos += 1
            end_pos = pos
            while end_pos < len(data) and not data[end_pos:end_pos + 1].isspace():
                end_pos += 1
            if end_pos == pos:
                return None
            fields.append(data[pos:end_pos])
            pos = end_pos + 1
        if fields[0] != b"PF":
            return None
        values = array("f")
        values.frombytes(data[pos:pos + 12 * int(fields[1]) * int(fields[2])])
        if (float(fields[3]) < 0) != (sys.byteorder == "little"):
            values.byteswap()
        lit = sum(1 for r, g, b in zip(values[0::3], values[1::3], values[2::3]) if max(r, g, b) > LIT_VALUE)
        return lit, sum(values)

    state = {"writer": None, "count": 0}

    def rendered(label):
        """(lit pixels, total brightness) of the USDRender's image at FRAME. Blocks the main thread."""
        state["count"] += 1
        path = os.path.join(work_dir, "m852-%d.pfm" % state["count"])
        if os.path.exists(path):
            os.remove(path)
        if state["writer"] is None:
            state["writer"] = app.createWriter(path)
            require(state["writer"] is not None, "create a .pfm writer")
            state["writer"].setPosition(400, 900)
            connect(state["writer"], 0, render)
        state["writer"].getParam("filename").setValue(path)
        started = time.time()
        app.renderBlocking(state["writer"], FRAME, FRAME)
        require(os.path.isfile(path), "%s: the render writes an image (%r)" % (label, str(render.getPersistentMessage() or "")))
        result = read_pfm(path)
        require(result is not None, "%s: the rendered image is a colour .pfm" % label)
        report("NOTE %s: %d lit pixels, brightness %.1f, %.1f s" % (label, result[0], result[1], time.time() - started))
        return result

    def viewer_pixels():
        """How many pixels of every VIEWER_ROW_STEP-th row of the first visible viewer are the points' red, on screen."""
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if not visible:
            return 0
        w = visible[0]
        top_left = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().convertToFormat(QImage.Format_RGB888)
        data = bytes(image.constBits())
        stride = image.bytesPerLine()
        count = 0
        for y in range(max(top_left.y(), 0), min(top_left.y() + w.height(), image.height()), VIEWER_ROW_STEP):
            first = y * stride + 3 * max(top_left.x(), 0)
            last = y * stride + 3 * min(top_left.x() + w.width(), image.width())
            count += sum(1 for r, b in zip(data[first:last:3], data[first + 2:last:3]) if r - b > VIEWER_COLOURED)
        return count

    def blank_viewer(label):
        """Disconnects the viewer and waits until the points are gone from it, so that any it shows later are new."""
        viewer.disconnectInput(0)
        seen = {"lit": time.time()}

        def blank():
            now = time.time()
            if viewer_pixels() > 0:
                seen["lit"] = now
            return now - seen["lit"] >= STEADY_S

        ok = yield ("until", blank, VIEWER_TIMEOUT_S)
        require(ok, "%s: the disconnected viewer shows no points" % label)

    def in_viewer(label):
        """Connects the blanked viewer and waits until it shows the points and no longer changes."""
        seen = {"count": -1, "since": time.time(), "asked": time.time()}
        connect(viewer, 0, render)

        def steady():
            now = time.time()
            count = viewer_pixels()
            # A request may be dropped, but asking again while one renders starts it over.
            if count < MIN_VIEWER_PIXELS and now - seen["asked"] >= FORCE_EVERY_S:
                seen["asked"] = now
                app.getViewer(viewer.getScriptName()).renderCurrentFrame(False)
            if count != seen["count"]:
                seen["count"] = count
                seen["since"] = now
            return count >= MIN_VIEWER_PIXELS and now - seen["since"] >= STEADY_S

        ok = yield ("until", steady, VIEWER_TIMEOUT_S)
        shot("m852-%s.png" % label)
        check(ok, "%s: the viewer shows the points (%d pixels)" % (label, seen["count"]))
        return seen["count"]

    def fell_back():
        if FALLBACK_TEXT in str(render.getPersistentMessage() or ""):
            return True
        try:
            with open(os.path.join(OUT, "natron.log"), errors="replace") as f:
                return "GPU compute is unavailable" in f.read()
        except OSError:
            return False

    def close(a, b, tolerance):
        return abs(a - b) <= tolerance * max(a, b)

    def load(name):
        param(read, "filename").setValue(stages[name])
        ok = yield ("until", lambda: "/World/Cam" in options(param(settings, "camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists /World/Cam (it lists %r; GeoToUSD says %r)"
                % (options(param(settings, "camera")), str(to_usd.getPersistentMessage() or "")))
        choose(param(settings, "camera"), "/World/Cam")
        yield ("sleep", SETTLE_MS)

    def matrix(label, cells, viewed=()):
        """Renders each (shape, blend) of cells, and shows the viewed ones in the viewer too. Checks them against each
        other and returns what was drawn."""
        drawn = {}
        seen = {}
        for shape, blend in cells:
            name = "%s-%s-%s" % (label, shape.lower(), blend.lower())
            if (shape, blend) in viewed:
                yield from blank_viewer(name)
            require(choose(utility_knob("PointShape"), shape), "%s: Point Shape is %s" % (name, shape))
            require(choose(utility_knob("PointBlend"), blend), "%s: Point Blend is %s" % (name, blend))
            drawn[shape, blend] = rendered(name)
            check(drawn[shape, blend][0] >= MIN_LIT, "%s: points are drawn (%d lit pixels)" % (name, drawn[shape, blend][0]))
            if (shape, blend) in viewed:
                seen[shape, blend] = yield from in_viewer(name)
                viewer.disconnectInput(0)
        for blend in BLENDS:
            disc, sphere, pixel = (drawn.get((shape, blend)) for shape in SHAPES)
            if disc and sphere:
                check(close(disc[0], sphere[0], SAME_COVERAGE),
                      "%s, %s: Sphere covers about what Disc does (%d, %d)" % (label, blend, sphere[0], disc[0]))
            if disc and pixel:
                check(pixel[0] < PIXEL_SHARE * disc[0],
                      "%s, %s: Pixel covers far less than Disc (%d, %d)" % (label, blend, pixel[0], disc[0]))
            disc, pixel = seen.get(("Disc", blend)), seen.get(("Pixel", blend))
            if disc is not None and pixel is not None:
                check(pixel < disc, "%s, %s: in the viewer, Pixel covers less than Disc (%d, %d)" % (label, blend, pixel, disc))
        for shape in SHAPES:
            opaque, additive = (drawn.get((shape, blend)) for blend in BLENDS)
            if opaque and additive:
                check(additive[1] > opaque[1],
                      "%s, %s: Additive is brighter than Opaque (%.1f, %.1f)" % (label, shape, additive[1], opaque[1]))
        return drawn

    def blur(label, sharp):
        """Opens the shutter on additive discs and checks they spread over more pixels than sharp."""
        choose(utility_knob("PointShape"), "Disc")
        choose(utility_knob("PointBlend"), "Additive")
        yield from load("blurred")
        blurred = rendered(label + "-blur")
        check(blurred[0] > BLUR_GROWTH * sharp[0], "%s: an open shutter smears the points (%d lit pixels, %d with it closed)"
              % (label, blurred[0], sharp[0]))
        yield from load("sharp")

    def use_mode(mode):
        require(choose(utility_knob("Device"), "GPU" if mode == "Raster" else "CPU"), "the Device is chosen for %s" % mode)
        require(choose(utility_knob("RenderMode"), mode), "Render Mode is %s" % mode)

    def steps():
        yield ("sleep", SETTLE_MS)
        section("setup")
        close_all_panels()
        connect(to_usd, 0, end)
        # The Camera menu is built from the stage at the current frame, where the particle stream starts empty.
        app.getViewer(viewer.getScriptName()).seek(FRAME)
        yield from load("sharp")
        require(choose(param(settings, "defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        param(settings, "NatronParamFormatSize").set(SIZE[0], SIZE[1])
        param(render, "headlight").setValue(False)
        utility_knob("PixelSamples").set(PIXEL_SAMPLES)
        utility_knob("RasterSamples").set(RASTER_SAMPLES)
        use_mode("Ray")

        section("particles, Ray")
        ray = yield from matrix("particles-ray", EVERY_CELL, (("Disc", "Opaque"), ("Pixel", "Opaque"), ("Sphere", "Additive")))
        yield from blur("particles-ray", ray["Disc", "Additive"])

        section("scatter, Ray")
        connect_points(look)
        yield from matrix("scatter-ray", SCATTER_CELLS)

        section("particles, Raster")
        connect_points(end)
        use_mode("Raster")
        # Without GPU compute the Raster render fails rather than falling back, so it is not attempted.
        if not fell_back():
            rendered("particles-raster-probe")
        if fell_back():
            report("SKIP Raster is not available on this device (%r)" % str(render.getPersistentMessage() or ""))
            check(not os.environ.get("NATRON_TEST_REQUIRE_GPU"),
                  "NATRON_TEST_REQUIRE_GPU is set but the device cannot rasterize")
            return
        raster = yield from matrix("particles-raster", RASTER_CELLS, (("Disc", "Additive"),))
        for shape, blend in (cell for cell in RASTER_CELLS if cell[0] != "Pixel"):
            a, b = raster[shape, blend][0], ray[shape, blend][0]
            check(close(a, b, SAME_COVERAGE), "%s, %s: Raster covers about what Ray does (%d, %d)" % (shape, blend, a, b))
        yield from blur("particles-raster", raster["Disc", "Additive"])

    def connect_points(node):
        to_usd.disconnectInput(0)
        connect(to_usd, 0, node)

    run(steps())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
