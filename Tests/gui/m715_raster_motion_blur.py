"""M715 - Utility Raster Motion Blur: what the 2D viewer draws for Natron Utility in Raster mode with the shutter open.

Graph: USDRead of a generated stage into USDRenderSettings (Default Renderer Natron Utility, Render Mode Raster,
Raster Samples 32, Device GPU where offered) into USDRender into Viewer1. Every stage is written by the script
(its camera looks down -Z from z = 4 at a 480x270 format, so one world unit at the plate's depth is the same
number of screen pixels in all of them); the textured plate's texture is generated too.
Motion is SPEED world units per frame, the camera shutter is one frame wide and centred on the frame, so a moving
edge smears over SPEED world units. The screen pixels per world unit are measured from the sharp card, and the
expected smear is SPEED * shutter * that scale.

What is read back is what the viewer draws: a screen grab of the first visible ViewerGL, the red channel along
its centre row (the same grab guitest.viewer_centre_colour reads), skipping the viewer's neutral-grey format
outline. The camera's shutter:open and shutter:close are authored as double, their schema type: a float opinion
reads as no value, a closed shutter. Checks:
  1. blurred card (fast card, shutter open, Raster Samples 32): each of the card's two edges is a band of
     intermediate values as wide as the motion over the shutter (BAND_MIN..BAND_MAX of it), with full-strength
     values between the bands;
  2. sharp card, the same stage with the shutter closed: the edge bands are at most SHARP_MAX_PX wide, and the
     card is as wide as its two world units at the measured scale;
  3. the same open-shutter stage at Raster Samples 1 is sharp too;
  4. camera move over a static textured plate (its texture edge sits at the screen centre): the one edge is
     smeared over the camera's motion over the shutter;
  5. stop: on the open-shutter card, Raster Samples is raised to a slow value and at once back to 1; the viewer
     shows the sharp frame within STOP_TIMEOUT_S, not the stale blurred one or a half-refined one, and the
     frame stays that way.
Where the device cannot rasterize (the node warns "Render Mode is Raster, but ...", or natron.log says GPU compute
is unavailable) the setup checks run, a SKIP says so, and the script ends: failing when NATRON_TEST_REQUIRE_GPU is
set, passing otherwise.

Screenshots (full window, one file each): m715-card-blurred.png, m715-card-sharp.png, m715-plate-camera-move.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots, the stages and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
UTILITY_ID = "HdNatronUtilityRendererPlugin"
FALLBACK_TEXT = "Render Mode is Raster, but"
SIZE = (480, 270)
RASTER_SAMPLES = 32
SLOW_RASTER_SAMPLES = 256
SPEED = 0.75
SHUTTER = 1.0
CARD_WIDTH_UNITS = 2.0
PLATE_TEXELS = 2048
# The band of values from EDGE_LOW to EDGE_HIGH of the way between the row's darkest and brightest value is the
# smear. The viewer's display transform bends a linear ramp, so the accepted width is a range, not a point.
EDGE_LOW = 0.05
EDGE_HIGH = 0.95
BAND_MIN = 0.6
BAND_MAX = 1.3
SHARP_MAX_PX = 4
MIN_CONTRAST = 60
STOP_TIMEOUT_S = 12.0
# The viewer draws the format's outline in neutral grey across the centre row. On a black frame it alone has
# contrast, and it reads as a sharp edge as wide as the format; the scene's colours here are never neutral.
OUTLINE_MIN = 20
OUTLINE_TOLERANCE = 3
STEADY_S = 0.75
FORCE_EVERY_S = 4.0

LIGHTS = """
    def DistantLight "Key"
    {
        float inputs:intensity = 3
        float inputs:angle = 0
        float3 xformOp:rotateXYZ = (-30, 20, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
"""


def stage(card_moves, camera_moves, shutter_open, shutter_close, texture_path=None):
    """usda text: a card or textured plate, a light, a camera at z = 4 whose shutter is [open, close] frames."""
    first, last = -999.0, 1001.0
    if card_moves:
        card_xform = ("double3 xformOp:translate.timeSamples = {\n            %g: (%g, 0, 0),\n            %g: (%g, 0, 0)\n        }"
                      % (first, SPEED * (first - 1), last, SPEED * (last - 1)))
    else:
        card_xform = "double3 xformOp:translate = (0, 0, 0)"
    if camera_moves:
        cam_xform = ("double3 xformOp:translate.timeSamples = {\n            %g: (%g, 0, 4),\n            %g: (%g, 0, 4)\n        }"
                     % (first, SPEED * (first - 1), last, SPEED * (last - 1)))
    else:
        cam_xform = "double3 xformOp:translate = (0, 0, 4)"
    if texture_path is None:
        body = """
    def Mesh "Card"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (
            interpolation = "vertex"
        )
        color3f[] primvars:displayColor = [(0.9, 0.35, 0.1)]
        %s
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
""" % card_xform
    else:
        body = """
    def Material "Textured"
    {
        token outputs:surface.connect = </World/Textured/Surface.outputs:surface>

        def Shader "Surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor.connect = </World/Textured/Image.outputs:rgb>
            float inputs:roughness = 1
            token outputs:surface
        }

        def Shader "Image"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @%s@
            token inputs:sourceColorSpace = "raw"
            token inputs:minFilter = "nearest"
            token inputs:magFilter = "nearest"
            float2 inputs:st.connect = </World/Textured/St.outputs:result>
            float3 outputs:rgb
        }

        def Shader "St"
        {
            uniform token info:id = "UsdPrimvarReader_float2"
            string inputs:varname = "st"
            float2 outputs:result
        }
    }

    def Mesh "Plate" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-6, -4, 0), (6, -4, 0), (6, 4, 0), (-6, 4, 0)]
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "vertex"
        )
        rel material:binding = </World/Textured>
    }
""" % texture_path
    return """#usda 1.0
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
        %s
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
%s%s}
""" % (shutter_open, shutter_close, cam_xform, body, LIGHTS)


try:
    import guitest
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of
    from PySide6.QtGui import QColor, QGuiApplication, QImage

    if not os.path.isdir(OUT):
        os.makedirs(OUT)

    half = SHUTTER / 2.0
    texture_path = os.path.join(OUT, "m715-plate-texture.png")
    # The renderer filters textures bilinearly whatever the shader's filter inputs say: a 2x1 texture would be one
    # ramp across the plate, so the texels are made narrower than a screen pixel and the edge stays a step.
    texture = QImage(PLATE_TEXELS, 1, QImage.Format_RGB32)
    for x in range(PLATE_TEXELS):
        texture.setPixelColor(x, 0, QColor(255, 0, 0) if x < PLATE_TEXELS // 2 else QColor(0, 0, 0))
    require(texture.save(texture_path), "write the %dx1 plate texture" % PLATE_TEXELS)
    stages = {}
    for name, args in (
            ("card-open", (True, False, -half, half)),
            ("card-closed", (True, False, 0.0, 0.0)),
            ("plate-open", (False, True, -half, half, texture_path))):
        stages[name] = os.path.join(OUT, "m715-%s.usda" % name)
        with open(stages[name], "w") as f:
            f.write(stage(*args))

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    render.setPosition(0, 200)
    viewer.setPosition(0, 300)

    def options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, *wanted):
        lowered = [i.lower() for i in options(param)]
        for w in wanted:
            if w.lower() in lowered:
                param.set(lowered.index(w.lower()))
                return True
        return False

    def utility_knob(suffix):
        for p in settings.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        return None

    def gpu_compute_unavailable():
        try:
            with open(os.path.join(OUT, "natron.log"), errors="replace") as f:
                return "GPU compute is unavailable" in f.read()
        except (IOError, OSError):
            return False

    def outline(c):
        return (c.red() >= OUTLINE_MIN and abs(c.red() - c.green()) <= OUTLINE_TOLERANCE
                and abs(c.green() - c.blue()) <= OUTLINE_TOLERANCE)

    def centre_row():
        """The red channel of the first visible viewer's centre row, left to right, from a screen grab, with the
        format outline's pixels replaced by their left neighbour's value."""
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if not visible:
            return None
        w = visible[0]
        top_left = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        y = top_left.y() + w.height() // 2
        if y < 0 or y >= image.height():
            return None
        row = []
        for x in range(max(top_left.x(), 0), min(top_left.x() + w.width(), image.width())):
            c = image.pixelColor(x, y)
            row.append((row[-1] if row else 0) if outline(c) else c.red())
        return row

    def measure(row):
        """Where the row's bright region is and how wide its edge bands are, or None if the row has no contrast.
        The bands count the values strictly between EDGE_LOW and EDGE_HIGH of the way from the darkest to the
        brightest value; the 50% crossings give the first and last position of the bright region."""
        if not row:
            return None
        lo, hi = min(row), max(row)
        if hi - lo < MIN_CONTRAST:
            return None
        low = lo + EDGE_LOW * (hi - lo)
        high = lo + EDGE_HIGH * (hi - lo)
        mid = lo + 0.5 * (hi - lo)
        bright = [i for i, v in enumerate(row) if v >= mid]
        return {
            "contrast": hi - lo,
            "band": sum(1 for v in row if low < v < high),
            "plateau": sum(1 for v in row if v >= high),
            "first": bright[0] if bright else None,
            "last": bright[-1] if bright else None,
        }

    def sharp(m):
        return m is not None and m["band"] <= 2 * SHARP_MAX_PX and m["plateau"] > 0

    def smeared(m):
        return m is not None and m["band"] > 2 * SHARP_MAX_PX

    shown = {"row": None}
    py_viewer = {}

    def force_render(label):
        """Asks the viewer for a fresh render of the current frame, bypassing the cache: the first request after a
        USD file change can be dropped, and nothing else asks again."""
        if "v" not in py_viewer:
            py_viewer["v"] = app.getViewer(viewer.getScriptName())
        py_viewer["v"].renderCurrentFrame(False)
        report("NOTE forced a viewer re-render (%s)" % label)

    def wait_for(accept, timeout=POLL_TIMEOUT_S, label="", force=True):
        """Steps that wait until accept(measure(centre row)) holds on a row that differs from the last accepted
        one (so a frame left over from the previous state cannot pass) and then until the row stops changing;
        returns the measurement, or None on timeout. With force, the viewer is asked to re-render now and
        every FORCE_EVERY_S until a row is accepted."""
        state = {"forced": None}

        def fresh():
            row = centre_row()
            if row is not None and row != shown["row"] and accept(measure(row)):
                return True
            if force and (state["forced"] is None or time.time() - state["forced"] >= FORCE_EVERY_S):
                state["forced"] = time.time()
                force_render(label)
            return False

        ok = yield ("until", fresh, timeout)
        if not ok:
            return None
        state = {"row": None, "since": time.time()}

        def steady():
            row = centre_row()
            if row != state["row"]:
                state["row"] = row
                state["since"] = time.time()
            return time.time() - state["since"] >= STEADY_S and accept(measure(row))

        ok = yield ("until", steady, timeout)
        if not ok:
            return None
        shown["row"] = state["row"]
        return measure(state["row"])

    def load(path):
        read.getParam("filename").setValue(path)
        ok = yield ("until", lambda: settings.getParam("camera") is not None
                    and "/World/Cam" in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists /World/Cam for %s" % os.path.basename(path))
        choose(settings.getParam("camera"), "/World/Cam")
        yield ("sleep", SETTLE_MS)

    def fell_back():
        return FALLBACK_TEXT in str(render.getPersistentMessage() or "")

    def check_band(label, m, scale, edges):
        """The smear: the band's width per edge in screen pixels against the motion over the shutter."""
        require(m is not None, "%s: the viewer shows the scene (the centre row has contrast)" % label)
        expected = SPEED * SHUTTER * scale
        per_edge = m["band"] / float(edges)
        report("NOTE %s: %.1f px band per edge, expected %.1f px (scale %.1f px per unit)" % (label, per_edge, expected, scale))
        check(BAND_MIN * expected <= per_edge <= BAND_MAX * expected,
              "%s: each edge is smeared over the motion in the shutter (%.1f px, expected %.1f px x %.1f..%.1f)"
              % (label, per_edge, expected, BAND_MIN, BAND_MAX))

    def main():
        yield ("sleep", SETTLE_MS)
        section("setup")
        guitest.close_all_panels()
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        yield from load(stages["card-open"])
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        mode = utility_knob("RenderMode")
        require(mode is not None, "the Natron Utility settings have a Render Mode parameter")
        samples = utility_knob("RasterSamples")
        require(samples is not None, "the Natron Utility settings have a Raster Samples parameter")
        pixel_samples = utility_knob("PixelSamples")
        if pixel_samples is not None:
            pixel_samples.set(1)
        device = utility_knob("Device")
        if device is not None:
            choose(device, "GPU")
        require(choose(mode, "Raster"), "Render Mode is Raster")
        samples.set(RASTER_SAMPLES)
        if gpu_compute_unavailable():
            report("SKIP GPU compute is unavailable on this host (natron.log); raster motion blur cannot be checked here")
            check(not os.environ.get("NATRON_TEST_REQUIRE_GPU"),
                  "NATRON_TEST_REQUIRE_GPU is set but GPU compute is unavailable")
            return
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", lambda: measure(centre_row()) is not None or fell_back(), POLL_TIMEOUT_S)
        require(ok, "the viewer shows a frame within %g s" % POLL_TIMEOUT_S)
        shown["row"] = centre_row()
        if fell_back():
            report("SKIP Raster rendered as Ray on this device (%r); raster motion blur cannot be checked here"
                   % str(render.getPersistentMessage()))
            check(not os.environ.get("NATRON_TEST_REQUIRE_GPU"),
                  "NATRON_TEST_REQUIRE_GPU is set but the device cannot rasterize (%r)" % str(render.getPersistentMessage()))
            return

        section("card")
        # The closed-shutter stage first: it gives the pixel scale the other checks compare to.
        yield from load(stages["card-closed"])
        m_sharp_closed = yield from wait_for(sharp, label="closed-shutter card")
        require(m_sharp_closed is not None, "the closed-shutter card is drawn sharp")
        card_px = m_sharp_closed["last"] - m_sharp_closed["first"]
        scale = card_px / CARD_WIDTH_UNITS
        check(card_px > 20, "the sharp card is %d px wide (%.1f px per world unit)" % (card_px, scale))
        check(m_sharp_closed["band"] <= 2 * SHARP_MAX_PX,
              "sharp card (shutter closed): edges are at most %d px wide each (%d px in both)" % (SHARP_MAX_PX, m_sharp_closed["band"]))
        shot("m715-card-sharp.png")

        yield from load(stages["card-open"])
        m_blur = yield from wait_for(smeared, label="open-shutter card")
        if m_blur is None:
            shot("m715-card-blurred.png")
        require(m_blur is not None, "the open-shutter card is drawn smeared within %g s" % POLL_TIMEOUT_S)
        check_band("blurred card", m_blur, scale, 2)
        check(m_blur["plateau"] > 0, "blurred card: full-strength values remain between the bands (%d px)" % m_blur["plateau"])
        shot("m715-card-blurred.png")

        samples.set(1)
        m_one = yield from wait_for(sharp, label="Raster Samples 1")
        check(m_one is not None, "Raster Samples 1: the open-shutter card is drawn sharp")
        if m_one is not None:
            check(m_one["band"] <= 2 * SHARP_MAX_PX,
                  "Raster Samples 1: edges are at most %d px wide each (%d px in both)" % (SHARP_MAX_PX, m_one["band"]))
        samples.set(RASTER_SAMPLES)

        section("camera")
        yield from load(stages["plate-open"])
        m_plate = yield from wait_for(smeared, label="plate camera move")
        if m_plate is None:
            shot("m715-plate-camera-move.png")
        require(m_plate is not None, "the static plate is drawn smeared by the camera move within %g s" % POLL_TIMEOUT_S)
        check_band("camera move over the plate", m_plate, scale, 1)
        shot("m715-plate-camera-move.png")

        section("stop")
        yield from load(stages["card-open"])
        m_before = yield from wait_for(smeared, label="card before stop")
        require(m_before is not None, "the open-shutter card is smeared again before the stop check")
        samples.set(SLOW_RASTER_SAMPLES)
        yield ("sleep", 100)
        started = time.time()
        samples.set(1)
        # No forced re-render: the viewer refreshing itself on the knob change is what is under test.
        m_after = yield from wait_for(sharp, STOP_TIMEOUT_S, force=False)
        elapsed = time.time() - started
        check(m_after is not None, "after Raster Samples %d then 1 the viewer shows the sharp frame within %g s (took %.1f s)"
              % (SLOW_RASTER_SAMPLES, STOP_TIMEOUT_S, elapsed))
        yield ("sleep", int(STEADY_S * 1000))
        check(sharp(measure(centre_row())), "the viewer stays on the sharp frame (no stale blurred frame comes back)")
        viewer.disconnectInput(0)

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
