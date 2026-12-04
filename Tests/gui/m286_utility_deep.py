"""Natron Utility deep output: a deep render merged with a 2D card by DeepMerge, flattened and viewed.

Scene (a stage the script writes with pxr): a camera, a render settings prim naming it (the stage's
renderSettingsPrimPath), a wide opaque yellow cube far from the camera, and two overlapping 50%-opaque
cards in front of it, a red one nearer the camera on the left and a blue one on the right. Graph:
USDRead into USDRenderSettings (Default Renderer Natron Utility) into a USDRender with Renderer Natron
Utility and Output set to Deep. A Rectangle (opaque green, transparent outside) goes through
DeepFromImage at a depth between the semi-transparent cards and the cube; DeepMerge takes the deep
render as A and the card as B (Combine), and DeepToImage feeds Viewer1. In a 1920x1080 window the
script:
  - checks the USDRender renders deep with no error: the DeepToImage of the render alone shows the cube
    and both cards on screen (m286-deep-flat.png), and none of the nodes carries an error message;
  - shows the merged result (m286-deep-merge.png) and samples the viewer in named regions: where the
    green card lies in front of the cube the cube is gone (green, not yellow); a cube-only area outside
    the card still shows the cube; where a semi-transparent card lies in front of the green card, that
    card's colour shows through over the green, less green than the card alone; in the overlap of both
    cards both colours show and green is weakest;
  - inserts a DeepCompact (Max Samples 2) after the render and checks its flattened result
    (m286-deep-compact.png) stays close to the uncompacted flatten, over the whole format area and in
    the three-sample overlap.
The relations are between colours sampled on screen, not exact values. The graph and the screenshots
are written to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check
passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
FORMAT_W = 480
FORMAT_H = 270
STEADY_S = 0.75
SETTLE_MS = 700
SAMPLES = 4
UTILITY_ID = "HdNatronUtilityRendererPlugin"
LIT_SUM = 12
# The 2D card sits between the front cards (view depths 7 and 7.5) and the cube (12).
CARD_DEPTH = 9.0
# Fractions (u from the left, v from the top) of the project format, from the camera's projection:
# focal length 24 and aperture 36 x 20.25 put the front cards at u 0.26..0.55 (red) and 0.46..0.72
# (blue), v 0.25..0.75, the cube at u 0.11..0.89, v 0.10..0.90 and the Rectangle at u 0.15..0.85,
# v 0.35..0.65.
REGIONS = {
    "cube_only": (0.5, 0.2),
    "card_over_cube": (0.2, 0.5),
    "red_front": (0.35, 0.5),
    "blue_front": (0.64, 0.5),
    "overlap": (0.5, 0.5),
}
CARD_RECT = (0.15, 0.35, 0.85, 0.65)
MIN_STEP = 25
MAX_COMPACT_DIFF = 0.02
MAX_COMPACT_OVERLAP = 12

try:
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdRender, UsdShade, Vt

    from guitest import (OUT, check, finish, plugin_problem, report, require, run, section, viewer_up,
                         widgets_of)

    def build_stage(path):
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        stage.SetStartTimeCode(0)
        stage.SetEndTimeCode(2)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())

        def material(name, colour, opacity):
            mat = UsdShade.Material.Define(stage, "/World/Looks/" + name)
            surface = UsdShade.Shader.Define(stage, "/World/Looks/%s/Surface" % name)
            surface.CreateIdAttr("UsdPreviewSurface")
            surface.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*colour))
            surface.CreateInput("opacity", Sdf.ValueTypeNames.Float).Set(opacity)
            surface.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.8)
            mat.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(), "surface")
            return mat

        def bind(prim, mat):
            UsdShade.MaterialBindingAPI.Apply(prim).Bind(mat)

        def card(name, x0, x1, z, colour):
            quad = UsdGeom.Mesh.Define(stage, "/World/" + name)
            quad.CreatePointsAttr(Vt.Vec3fArray([Gf.Vec3f(x0, -1.5, z), Gf.Vec3f(x1, -1.5, z),
                                                 Gf.Vec3f(x1, 1.5, z), Gf.Vec3f(x0, 1.5, z)]))
            quad.CreateFaceVertexCountsAttr(Vt.IntArray([4]))
            quad.CreateFaceVertexIndicesAttr(Vt.IntArray([0, 1, 2, 3]))
            quad.CreateNormalsAttr(Vt.Vec3fArray([Gf.Vec3f(0, 0, 1)] * 4))
            quad.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
            quad.CreateDoubleSidedAttr(True)
            bind(quad.GetPrim(), material(name, colour, 0.5))

        cube = UsdGeom.Cube.Define(stage, "/World/Cube")
        cube.CreateSizeAttr(1.0)
        cube.AddTranslateOp().Set(Gf.Vec3d(0, 0, -2))
        cube.AddScaleOp().Set(Gf.Vec3f(14, 4, 1))
        bind(cube.GetPrim(), material("Yellow", (0.9, 0.8, 0.1), 1.0))
        card("RedCard", -2.5, 0.5, 3.0, (0.9, 0.05, 0.05))
        card("BlueCard", -0.5, 2.5, 2.5, (0.05, 0.1, 0.9))

        light = UsdLux.DistantLight.Define(stage, "/World/Key")
        light.CreateIntensityAttr(3.0)
        light.CreateAngleAttr(0.0)
        light.AddRotateXYZOp().Set(Gf.Vec3f(-30, 0, 0))

        camera = UsdGeom.Camera.Define(stage, "/World/Cam")
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 200.0))
        camera.AddTranslateOp().Set(Gf.Vec3d(0, 0, 10.0))

        settings = UsdRender.Settings.Define(stage, "/Render/Settings")
        stage.SetMetadata("renderSettingsPrimPath", "/Render/Settings")
        settings.CreateCameraRel().SetTargets([camera.GetPath()])
        settings.CreateResolutionAttr(Gf.Vec2i(FORMAT_W, FORMAT_H))
        product = UsdRender.Product.Define(stage, "/Render/Products/main")
        var = UsdRender.Var.Define(stage, "/Render/Vars/color")
        var.CreateSourceNameAttr("color")
        var.CreateSourceTypeAttr(UsdRender.Tokens.raw)
        product.CreateOrderedVarsRel().SetTargets([var.GetPath()])
        settings.CreateProductsRel().SetTargets([product.GetPath()])
        stage.GetRootLayer().Save()

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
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

    def utility_knob(node, suffix):
        for p in node.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        return None

    def set_format(settings):
        """The project format and the settings prim's resolution, which USDRender renders at."""
        app.addFormat("m286Deep %dx%d" % (FORMAT_W, FORMAT_H))
        wanted = "%dx%d" % (FORMAT_W, FORMAT_H)
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "m286Deep" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = settings.getParam("NatronParamFormatSize")
        require(dims is not None, "the settings node has a format Size parameter")
        dims.set(FORMAT_W, FORMAT_H)

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def viewer_crop():
        v = viewer_gl()
        if v is None:
            return None
        QApplication.processEvents()
        origin = v.mapToGlobal(v.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(origin.x(), origin.y(), v.width(), v.height())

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

    def pixels(image, step=2):
        """(r, g, b) of every step-th pixel, rows top to bottom."""
        out = []
        for y in range(0, image.height(), step):
            for x in range(0, image.width(), step):
                p = image.pixel(x, y)
                out.append(((p >> 16) & 255, (p >> 8) & 255, p & 255))
        return out

    def sample(image, u, v, radius=3):
        """Mean (r, g, b) of the pixels within radius of the point at fractions (u, v) of image."""
        cx, cy = int(u * image.width()), int(v * image.height())
        total, count = [0, 0, 0], 0
        for y in range(max(0, cy - radius), min(image.height(), cy + radius + 1)):
            for x in range(max(0, cx - radius), min(image.width(), cx + radius + 1)):
                p = image.pixel(x, y)
                total[0] += (p >> 16) & 255
                total[1] += (p >> 8) & 255
                total[2] += p & 255
                count += 1
        return tuple(t / float(count) for t in total) if count else (0.0, 0.0, 0.0)

    def sample_all(image):
        return dict((name, sample(image, u, v)) for name, (u, v) in REGIONS.items())

    def fmt(c):
        return "(%.0f, %.0f, %.0f)" % c

    def mean_difference(a, b):
        """Mean absolute channel difference, 0..1, over the pixels lit in either; None if sizes differ."""
        if len(a) != len(b):
            return None
        total, count = 0, 0
        for pa, pb in zip(a, b):
            if sum(pa) > LIT_SUM or sum(pb) > LIT_SUM:
                total += abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2])
                count += 3
        return total / (255.0 * count) if count else 0.0

    def steady_viewer():
        """A predicate true once the viewer's image is current and the format's area has not changed for STEADY_S
        and is not all dark."""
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
            signature = tuple(image.pixel(x, y) for y in range(0, image.height(), 4) for x in range(0, image.width(), 4))
            if not seen or seen[-1] != signature:
                del seen[:]
                seen.append(signature)
                since[0] = time.time()
            lit = any(sum(((p >> 16) & 255, (p >> 8) & 255, p & 255)) > LIT_SUM for p in signature)
            return lit and time.time() - since[0] >= STEADY_S

        return settled

    def view(viewer, node, filename):
        """Connects the viewer to node, waits for it to settle, saves the viewer's screenshot, and
        returns (colours at REGIONS, pixels of the format's area), or None."""
        viewer.disconnectInput(0)
        yield ("sleep", 300)
        require(viewer.connectInput(0, node), "connect Viewer1 to %s" % node.getScriptName())
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", steady_viewer(), RENDER_TIMEOUT_S)
        check(ok, "the viewer settles on a lit image of %s" % node.getScriptName())
        image, area = viewer_crop(), format_crop()
        if image is None or area is None:
            check(False, "the viewer and its format area are on screen for %s" % node.getScriptName())
            return None
        path = os.path.join(OUT, filename)
        image.save(path)
        report("SHOT " + path)
        colours = sample_all(area)
        report("NOTE %s regions %s" % (filename, dict((k, fmt(c)) for k, c in colours.items())))
        return colours, pixels(area)

    def messages(*nodes):
        out = []
        for n in nodes:
            m = n.getPersistentMessage() or ""
            if m:
                out.append("%s: %s" % (n.getScriptName(), m))
        return out

    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    scene_path = os.path.join(OUT, "m286-scene.usda")
    build_stage(scene_path)

    read = make("USDRead", 0, 0)
    settings = make("USDRenderSettings", 0, 100)
    render = make("USDRender", 0, 200)
    card = make("Rectangle", 300, 100)
    from_image = make("DeepFromImage", 300, 200)
    merge = make("DeepMerge", 150, 300)
    flat_merge = make("DeepToImage", 150, 400)
    flat_render = make("DeepToImage", -150, 300)
    compact = make("DeepCompact", -150, 250)
    flat_compact = make("DeepToImage", -300, 350)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 550)
    viewer.disconnectInput(0)

    def steps():
        section("deep render")
        read.getParam("filename").setValue(scene_path)
        require(settings.connectInput(0, read), "connect USDRead1 to USDRenderSettings1")
        require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(render.getParam("renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
        kind = render.getParam("outputKind")
        require(kind is not None and choose(kind, "deep"), "USDRender's Output lists Deep (%r)" % (options(kind) if kind else None))
        ok = yield ("until", lambda: settings.getParam("camera") is not None and "/World/Cam" in options(settings.getParam("camera")),
                    POLL_TIMEOUT_S)
        check(ok, "the settings' Camera menu lists /World/Cam")
        if ok:
            choose(settings.getParam("camera"), "/World/Cam")
        set_format(settings)
        samples = utility_knob(settings, "PixelSamples")
        if samples is not None:
            samples.set(SAMPLES)
        else:
            report("NOTE no Pixel Samples parameter found")

        require(flat_render.connectInput(0, render), "connect a DeepToImage to the deep USDRender")

        # The 2D card: an opaque green rectangle, transparent outside, placed in the project format.
        left, top, right, bottom = CARD_RECT
        card.getParam("bottomLeft").set(left * FORMAT_W, (1.0 - bottom) * FORMAT_H)
        card.getParam("size").set((right - left) * FORMAT_W, (bottom - top) * FORMAT_H)
        card.getParam("softness").setValue(0.0)
        card.getParam("color1").set(0.0, 1.0, 0.0, 1.0)
        card.getParam("color0").set(0.0, 0.0, 0.0, 0.0)
        require(from_image.connectInput(0, card), "connect DeepFromImage to the Rectangle")
        depth = from_image.getParam("depth")
        require(depth is not None, "DeepFromImage has a Depth parameter")
        depth.setValue(CARD_DEPTH)
        require(merge.connectInput(0, render), "connect DeepMerge's A to the deep USDRender")
        require(merge.connectInput(1, from_image), "connect DeepMerge's B to DeepFromImage")
        require(choose(merge.getParam("operation"), "combine"), "DeepMerge's Operation lists Combine")
        require(flat_merge.connectInput(0, merge), "connect a DeepToImage to DeepMerge")
        yield ("sleep", SETTLE_MS)

        flat = yield from view(viewer, flat_render, "m286-deep-flat.png")
        problems = messages(render, settings, flat_render)
        check(not any("error" in p.lower() for p in problems), "the deep render and its DeepToImage carry no error (%r)" % problems)
        require(flat is not None, "the deep render is on screen")
        f, flat_pixels = flat
        report("NOTE deep render alone: %s" % dict((k, fmt(c)) for k, c in f.items()))
        cube = f["cube_only"]
        check(cube[0] > MIN_STEP and cube[1] > MIN_STEP and cube[0] > cube[2] + MIN_STEP and cube[1] > cube[2] + MIN_STEP,
              "the deep render shows the opaque yellow cube where nothing is in front of it %s" % fmt(cube))
        check(f["red_front"][0] > f["red_front"][2] + MIN_STEP and f["red_front"][0] > cube[0] - MIN_STEP and f["red_front"][1] < cube[1] - MIN_STEP,
              "the red card over the cube shows red through it, less green than the cube alone %s vs %s" % (fmt(f["red_front"]), fmt(cube)))
        check(f["blue_front"][2] > cube[2] + MIN_STEP and f["blue_front"][0] < cube[0] - MIN_STEP,
              "the blue card over the cube adds blue and loses red %s vs %s" % (fmt(f["blue_front"]), fmt(cube)))
        check(f["overlap"][2] > cube[2] + MIN_STEP and f["overlap"][0] > f["blue_front"][0] + MIN_STEP // 2,
              "where the cards overlap both colours show %s" % fmt(f["overlap"]))

        section("merge with a 2D card")
        merged = yield from view(viewer, flat_merge, "m286-deep-merge.png")
        problems = messages(merge, from_image, card, flat_merge)
        check(not any("error" in p.lower() for p in problems), "DeepMerge, DeepFromImage and DeepToImage carry no error (%r)" % problems)
        require(merged is not None, "the merged image is on screen")
        m, _ = merged
        green = m["card_over_cube"]
        check(green[1] > 200 and green[0] < MIN_STEP * 2 and green[2] < MIN_STEP * 2,
              "the card in front of the opaque cube hides it and shows its own green %s" % fmt(green))
        check(m["cube_only"][0] > MIN_STEP and m["cube_only"][0] > m["cube_only"][2] + MIN_STEP and m["cube_only"][1] > m["cube_only"][2] + MIN_STEP,
              "outside the card the cube still shows %s" % fmt(m["cube_only"]))
        check(m["cube_only"][0] > green[0] + MIN_STEP, "cube-only area has more red than the card over the cube")
        red = m["red_front"]
        check(red[0] > green[0] + MIN_STEP and red[1] < green[1] - MIN_STEP and red[1] > MIN_STEP,
              "the red card in front of the 2D card tints it red and still lets green through %s vs %s" % (fmt(red), fmt(green)))
        blue = m["blue_front"]
        check(blue[2] > green[2] + MIN_STEP and blue[1] < green[1] - MIN_STEP and blue[1] > MIN_STEP,
              "the blue card in front of the 2D card tints it blue and still lets green through %s vs %s" % (fmt(blue), fmt(green)))
        both = m["overlap"]
        check(both[0] > green[0] + MIN_STEP // 2 and both[2] > green[2] + MIN_STEP // 2,
              "in the overlap both cards' colours show over the 2D card %s" % fmt(both))
        check(both[1] < red[1] and both[1] < blue[1] and both[1] > 0,
              "in the overlap the 2D card's green is weakest (%.0f vs %.0f and %.0f)" % (both[1], red[1], blue[1]))
        check(both[2] < blue[2] - 10,
              "the red card in front of the blue one attenuates the blue behind it (%.0f vs %.0f)" % (both[2], blue[2]))

        section("compaction")
        compact.getParam("maxSamples").setValue(2)
        compact.getParam("mergeDistance").setValue(0.0)
        require(compact.connectInput(0, render), "connect DeepCompact to the deep USDRender")
        require(flat_compact.connectInput(0, compact), "connect a DeepToImage to DeepCompact")
        compacted = yield from view(viewer, flat_compact, "m286-deep-compact.png")
        problems = messages(compact, flat_compact)
        check(not any("error" in p.lower() for p in problems), "DeepCompact carries no error (%r)" % problems)
        require(compacted is not None, "the compacted flatten is on screen")
        c, compact_pixels = compacted
        d = mean_difference(compact_pixels, flat_pixels)
        check(d is not None and d < MAX_COMPACT_DIFF,
              "Max Samples 2 flattens close to the uncompacted render (mean difference %s over lit pixels, wanted < %.2f)"
              % ("n/a" if d is None else "%.4f" % d, MAX_COMPACT_DIFF))
        for name in ("overlap", "red_front", "blue_front", "cube_only"):
            worst = max(abs(a - b) for a, b in zip(c[name], f[name]))
            check(worst < MAX_COMPACT_OVERLAP,
                  "compacted and uncompacted agree in %s (%s vs %s)" % (name, fmt(c[name]), fmt(f[name])))
        info = compact.getParam("info")
        report("NOTE DeepCompact info %r" % (info.get() if info is not None else None))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
