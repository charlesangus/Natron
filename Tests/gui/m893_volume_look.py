"""USDVolumeMaterial's fire look in Storm: a Blackbody emission with a scatter emission added.

Graph: USDRead of a generated stage (a camera, no lights) and a USDVolume on the fixture
Tests/fixtures/volume-sphere.0001.vdb (density, temperature and velocity grids), into a USDMerge,
then a USDAssignMaterial binding the USDVolume's prim to a USDVolumeMaterial, USDRenderSettings
(camera /World/Cam, RENDER_SIZE, Storm) and USDRender, written through a Write and shown in
Viewer1.

The material's Emission Mode is Blackbody on the temperature grid, Kelvin Min KELVIN_MIN to Kelvin
Max KELVIN_MAX, with Density low so that the glow shows through.

Checks, each on a Storm render of frame 1 written to $NATRON_GUI_TEST_OUT:
  - dark:     Emission Mode Grid at Emission Strength 0, m893_volume_look_dark.png, the volume
              giving off no light of its own, only the grey scattering fill: the baseline. A
              pixel of a later render is lit when its 8-bit channels sum above the dark
              render's by more than LIT_SUM. The volume's footprint is where the dark render's
              alpha is above 0, grown by MARGIN pixels;
  - fire:     the Blackbody alone, m893_volume_look_fire.png: lit pixels cover at least
              MIN_LIT_FRACTION of the frame, all of them inside the footprint and none in the
              border ring BORDER pixels wide, and the lit pixels' mean gain over the dark
              render is red-dominant as a fire is;
  - scatter:  the Blackbody plus a scatter emission on the density grid, red-orange
              SCATTER_COLOR at SCATTER_STRENGTH, m893_volume_look_scatter.png: the scatter
              brightens the fire's lit pixels' mean red by at least MIN_CHANGE / 255, adds
              more red than blue, and still lights nothing outside the footprint.
The viewer is shot on the scatter look as m893_volume_look_viewer.png.

Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
VIEWER_SETTLE_MS = 2500
STARTUP_TIMEOUT_S = 60.0
RENDER_SIZE = (480, 270)
STORM_ID = "HdStormRendererPlugin"
# Emission Mode's choices.
MODE_GRID = 0
MODE_BLACKBODY = 2
KELVIN_MIN = 1000.0
KELVIN_MAX = 2500.0
# The fire's red peaks near 200 of 255 and the scatter emission adds up to about 0.3 linear on
# top, so that neither clips: a clipped red would hide how much red the scatter adds.
INTENSITY = 0.2
DENSITY = 0.5
SCATTER_COLOR = (1.0, 0.35, 0.1)
SCATTER_STRENGTH = 0.25
# The Blackbody below 2500 K lights almost only the red channel, so the sum's gain is about the red's.
LIT_SUM = 30
MIN_LIT_FRACTION = 0.002
MIN_RED_OVER_BLUE = 1.3
MIN_CHANGE = 6
BORDER = 6
# Emission is added unscaled by the extinction, so the thin rim of the sphere glows where its
# alpha rounds to 0; on Storm that glow reaches 2 pixels past the dark render's coverage.
MARGIN = 3

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 1
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 50
        float horizontalAperture = 20.955
        float verticalAperture = 11.787
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
"""

try:
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QImage
    from PySide6.QtTest import QTest

    from guitest import FIXTURES, OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    stage_path = os.path.join(OUT, "m893-volume-look-stage.usda")
    with open(stage_path, "w") as f:
        f.write(STAGE)
    vdb = os.path.join(FIXTURES, "volume-sphere.0001.vdb")
    require(os.path.isfile(vdb), "the volume fixture exists")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    read = make("USDRead", 0, 0)
    volume = make("USDVolume", 200, 0)
    merge = make("USDMerge", 100, 100)
    material = make("USDVolumeMaterial", 300, 100)
    assign = make("USDAssignMaterial", 100, 200)
    settings = make("USDRenderSettings", 100, 300)
    render = make("USDRender", 100, 400)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 500)

    param(read, "filename").setValue(stage_path)
    param(volume, "file").setValue(vdb)
    volume_path = param(volume, "primPath").getValue()
    require(bool(volume_path), "the USDVolume has a prim path")
    param(assign, "primPattern").setValue(volume_path)
    require(merge.connectInput(0, read), "connect the USDMerge to the USDRead")
    require(merge.connectInput(1, volume), "connect the USDMerge to the USDVolume")
    require(assign.connectInput(0, merge), "connect the USDAssignMaterial's Scene input to the USDMerge")
    require(assign.connectInput(1, material), "connect the USDAssignMaterial's Material input to the USDVolumeMaterial")
    require(settings.connectInput(0, assign), "connect the USDRenderSettings to the USDAssignMaterial")
    require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")

    writer_path = os.path.join(OUT, "m893_volume_look_work.png")
    writer = app.createWriter(writer_path)
    require(writer is not None, "create a Write")
    writer.setPosition(300, 400)
    require(writer.connectInput(0, render), "connect the Write to the USDRender")

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, wanted):
        ids = [o.lower() for o in options(p)]
        if wanted.lower() in ids:
            p.set(ids.index(wanted.lower()))
            return True
        return False

    def set_size(size):
        app.addFormat("m893look %dx%d" % size)
        wanted = "%dx%d" % size
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = options(fmt)
            index = next((i for i, o in enumerate(ids) if "m893look" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = param(settings, "NatronParamFormatSize")
        dims.set(size[0], size[1])

    def render_to(name):
        """Renders frame 1 to m893_volume_look_<name>.png; returns the ARGB QImage or None."""
        if os.path.exists(writer_path):
            os.remove(writer_path)
        param(writer, "filename").setValue(writer_path)
        app.renderBlocking(writer, 1, 1)
        if not os.path.isfile(writer_path):
            for node in (render, settings, assign, material, volume, writer):
                message = node.getPersistentMessage() or ""
                if message:
                    report("NOTE %s: %s" % (node.getScriptName(), message))
            return None
        image = QImage(writer_path)
        if image.isNull():
            return None
        kept = os.path.join(OUT, "m893_volume_look_%s.png" % name)
        image.save(kept)
        report("SHOT " + kept)
        return image.convertToFormat(QImage.Format_ARGB32)

    def channels(c):
        return ((c >> 16) & 255, (c >> 8) & 255, c & 255, (c >> 24) & 255)

    def footprint_of(base):
        """A row-major bytearray, 1 where base's alpha is above 0 or within MARGIN pixels of such a
        pixel (a square neighbourhood), and whether base has any transparent pixel at all."""
        w, h = base.width(), base.height()
        covered = bytearray(w * h)
        transparent = False
        for y in range(h):
            for x in range(w):
                if (base.pixel(x, y) >> 24) & 255:
                    covered[y * w + x] = 1
                else:
                    transparent = True
        rows = bytearray(w * h)
        for y in range(h):
            for x in range(w):
                if covered[y * w + x]:
                    lo, hi = max(0, x - MARGIN), min(w, x + MARGIN + 1)
                    rows[y * w + lo:y * w + hi] = b"\x01" * (hi - lo)
        grown = bytearray(w * h)
        for y in range(h):
            for x in range(w):
                if rows[y * w + x]:
                    for yy in range(max(0, y - MARGIN), min(h, y + MARGIN + 1)):
                        grown[yy * w + x] = 1
        return grown, transparent

    def survey(image, base, footprint):
        """The lit pixels' mean (red, green, blue), their mean gain over base, how many are lit, how
        many lit pixels fall outside footprint or in the border ring, and the pixel count, sampling
        every second pixel. A pixel is lit when it is brighter than base's by more than LIT_SUM."""
        w, h = image.width(), image.height()
        if base.size() != image.size():
            return [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], 0, 0, 0
        sums = [0.0, 0.0, 0.0]
        gains = [0.0, 0.0, 0.0]
        lit = 0
        outside = 0
        total = 0
        for y in range(0, h, 2):
            for x in range(0, w, 2):
                total += 1
                r, g, b, _ = channels(image.pixel(x, y))
                br, bg, bb, _ = channels(base.pixel(x, y))
                if (r + g + b) - (br + bg + bb) <= LIT_SUM:
                    continue
                lit += 1
                sums[0] += r
                sums[1] += g
                sums[2] += b
                gains[0] += r - br
                gains[1] += g - bg
                gains[2] += b - bb
                border = x < BORDER or y < BORDER or x >= w - BORDER or y >= h - BORDER
                if border or not footprint[y * w + x]:
                    outside += 1
        mean = [s / lit for s in sums] if lit else [0.0, 0.0, 0.0]
        gain = [s / lit for s in gains] if lit else [0.0, 0.0, 0.0]
        return mean, gain, lit, outside, total

    def mean_where_lit(image, lit_in, base):
        """The mean (red, green, blue) of image over the pixels lit in lit_in against base, so that two
        renders are compared over the same pixels."""
        sums = [0.0, 0.0, 0.0]
        count = 0
        for y in range(0, lit_in.height(), 2):
            for x in range(0, lit_in.width(), 2):
                r, g, b, _ = channels(lit_in.pixel(x, y))
                br, bg, bb, _ = channels(base.pixel(x, y))
                if (r + g + b) - (br + bg + bb) <= LIT_SUM:
                    continue
                pr, pg, pb, _ = channels(image.pixel(x, y))
                sums[0] += pr
                sums[1] += pg
                sums[2] += pb
                count += 1
        return [v / count for v in sums] if count else [0.0, 0.0, 0.0]

    def set_blackbody():
        param(material, "emissionMode").setValue(MODE_BLACKBODY)
        param(material, "temperatureField").setValue("temperature")
        param(material, "kelvinMin").setValue(KELVIN_MIN)
        param(material, "kelvinMax").setValue(KELVIN_MAX)
        param(material, "intensity").setValue(INTENSITY)

    def set_scatter(field):
        param(material, "scatterEmissionField").setValue(field)
        param(material, "scatterEmissionColor").set(SCATTER_COLOR[0], SCATTER_COLOR[1], SCATTER_COLOR[2], 1.0)
        param(material, "scatterEmissionStrength").setValue(SCATTER_STRENGTH)

    def main():
        section("setup")
        set_size(RENDER_SIZE)
        camera = param(settings, "camera")
        ok = yield ("until", lambda: "/World/Cam" in options(camera), POLL_TIMEOUT_S)
        check(ok and choose(camera, "/World/Cam"), "the settings' Camera menu lists /World/Cam (%r)" % (options(camera),))
        renderer = param(settings, "defaultRenderer")
        require(choose(renderer, STORM_ID), "Storm is listed by the Default Renderer menu (%r)" % (options(renderer),))
        param(material, "density").setValue(DENSITY)

        section("dark")
        param(material, "emissionMode").setValue(MODE_GRID)
        param(material, "emissionStrength").setValue(0.0)
        yield ("sleep", SETTLE_MS)
        dark = render_to("dark")
        require(dark is not None, "the dark look wrote an image")
        footprint, footprint_known = footprint_of(dark)

        section("fire")
        set_blackbody()
        yield ("sleep", SETTLE_MS)
        fire = render_to("fire")
        fire_mean = None
        if check(fire is not None, "the fire look wrote an image"):
            fire_mean, fire_gain, lit, outside, total = survey(fire, dark, footprint)
            fraction = lit / float(total) if total else 0.0
            report("NOTE fire: %d lit of %d, mean RGB %.1f %.1f %.1f, gain over dark %.1f %.1f %.1f"
                   % ((lit, total) + tuple(fire_mean) + tuple(fire_gain)))
            check(fraction >= MIN_LIT_FRACTION, "the blackbody lights the volume (%.4f of the frame, wanted >= %.4f)" % (fraction, MIN_LIT_FRACTION))
            if not footprint_known:
                report("NOTE the render's background is opaque, so only the border ring tells lit pixels outside the volume")
            check(outside == 0, "no pixel outside the volume is lit (%d)" % outside)
            check(fire_gain[0] > 0 and fire_gain[0] >= fire_gain[1] and fire_gain[0] > MIN_RED_OVER_BLUE * fire_gain[2],
                  "the fire is red-dominant (gain over dark R %.1f, G %.1f, B %.1f)" % tuple(fire_gain))

        section("scatter")
        set_scatter("density")
        yield ("sleep", SETTLE_MS)
        scatter = render_to("scatter")
        if check(scatter is not None, "the scatter look wrote an image") and fire_mean is not None and scatter.size() == fire.size():
            mean, _, lit, outside, total = survey(scatter, dark, footprint)
            report("NOTE scatter: %d lit of %d, mean RGB %.1f %.1f %.1f" % (lit, total, mean[0], mean[1], mean[2]))
            before = mean_where_lit(fire, fire, dark)
            after = mean_where_lit(scatter, fire, dark)
            red_gain = after[0] - before[0]
            blue_gain = after[2] - before[2]
            check(red_gain >= MIN_CHANGE, "the scatter emission brightens the fire's red (%.1f / 255)" % red_gain)
            check(red_gain > blue_gain, "the scatter emission adds more red than blue (red %.1f, blue %.1f)" % (red_gain, blue_gain))
            check(outside == 0, "with the scatter emission no pixel outside the volume is lit (%d)" % outside)

        section("viewer")
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        check(ok, "the viewer shows the render")
        yield ("sleep", VIEWER_SETTLE_MS)
        for w in widgets_of("ViewerGL"):
            if w.isVisible():
                QTest.keyClick(w, Qt.Key_F)
                break
        yield ("sleep", SETTLE_MS)
        shot("m893_volume_look_viewer.png")

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
