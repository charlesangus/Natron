"""Natron Utility AOVs: a lit, animated scene rendered to a multi-layer EXR, read back, and shown layer by layer.

Scene (a stage the script writes with pxr): a ground, a red sphere, a mirror sphere and a blue cube
that moves along X, a camera with an open shutter, and two distant lights in the light groups key and
fill. Graph: USDRead into USDRenderSettings (Default Renderer Natron Utility, Custom AOVs rows for
color, depth, N, P, motionFwd, albedo, diffuse, specular, lightgroup:key, lightgroup:fill and
CryptoObject00) into a USDRender whose Renderer is set to Natron Utility explicitly, into a Write
(EXR, every channel). In a 1920x1080 window the script:
  - renders frame 1 to the EXR and lists its channels and header with oiiotool: every layer's
    channels are there, the motionFwd X channel is positive, and the header carries
    cryptomatte/<id>/{name,hash,conversion,manifest} for CryptoObject, the id being the first seven hex
    digits of the MD5 of the name and the manifest naming both spheres;
  - reads the EXR back with a Read node into Viewer1 and picks each layer in the viewer's Layer menu
    (found by its tooltip, not the Alpha Channel menu), waits until the viewer's layer knob names it
    and the image is current and steady, and saves one screenshot of the viewer (m285-<layer>.png);
  - compares the project format's area of those shots: every layer differs from the beauty by a mean
    absolute difference over the lit pixels well above the difference between two captures of the
    beauty (diffuse, most of this scene's beauty, over the metallic mirror sphere only), and the key
    and fill light groups differ from each other;
  - builds a second USDRender on a stage whose render settings prim names no renderer, with its
    Renderer left on Scene Default and no USDRenderSettings node, and checks the viewer lists the N and P
    layers only Natron Utility renders (m285-scene-default.png).

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots, the stages, the EXR and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import hashlib
import os
import re
import subprocess
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 90.0
FORMAT_W = 480
FORMAT_H = 270
STEADY_S = 0.75
SETTLE_MS = 700
LAYER_MENU_TOOLTIP = "The layer that the Viewer node will fetch"
# On-screen 8-bit display values: a pixel is lit when its channels sum above LIT_SUM, and two shots
# differ when their mean absolute difference over pixels lit in either exceeds MIN_LAYER_DIFF.
LIT_SUM = 12
MIN_LAYER_DIFF = 0.03
MAX_REPEAT_DIFF = 0.005
UTILITY_ID = "HdNatronUtilityRendererPlugin"
SAMPLES = 4
FRAME = 1
MIN_MOTION_PIXELS = 1.0
# The mirror sphere's centre and an inner radius, as fractions of the format's width and height: the
# scene is lit mostly diffusely, so only there must the diffuse layer differ from the beauty in full.
MIRROR_CENTRE = (0.5, 164.0 / 270.0)
MIRROR_INNER_RADIUS = 20.0 / 480.0

# AOV (a Custom AOVs row's name) to the layer it renders to.
AOV_LAYERS = [
    ("color", "rgba"),
    ("depth", "depth"),
    ("N", "N"),
    ("P", "P"),
    ("motionFwd", "motionFwd"),
    ("albedo", "albedo"),
    ("diffuse", "diffuse"),
    ("specular", "specular"),
    ("lightgroup:key", "lightgroup_key"),
    ("lightgroup:fill", "lightgroup_fill"),
    ("CryptoObject00", "CryptoObject00"),
]
BEAUTY = "rgba"
CRYPTO_LAYER = "CryptoObject00"
CRYPTO_NAME = "CryptoObject"
CRYPTO_PRIMS = ("RedSphere", "MirrorSphere")
SCENE_DEFAULT_VARS = ("color", "N", "P")
SCENE_DEFAULT_LAYERS = ("N", "P")

try:
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdRender, UsdShade

    from guitest import (OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

    def build_stage(path, with_settings):
        """The scene at path; with_settings adds a render settings prim that names no renderer."""
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        stage.SetStartTimeCode(0)
        stage.SetEndTimeCode(2)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())

        def material(name, colour, metallic, roughness):
            mat = UsdShade.Material.Define(stage, "/World/Looks/" + name)
            surface = UsdShade.Shader.Define(stage, "/World/Looks/%s/Surface" % name)
            surface.CreateIdAttr("UsdPreviewSurface")
            surface.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*colour))
            surface.CreateInput("metallic", Sdf.ValueTypeNames.Float).Set(metallic)
            surface.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(roughness)
            mat.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(), "surface")
            return mat

        def bind(prim, mat):
            UsdShade.MaterialBindingAPI.Apply(prim).Bind(mat)

        ground = UsdGeom.Cube.Define(stage, "/World/Ground")
        ground.CreateSizeAttr(1.0)
        ground.AddTranslateOp().Set(Gf.Vec3d(0, -1.15, 0))
        ground.AddScaleOp().Set(Gf.Vec3f(16, 0.1, 16))
        bind(ground.GetPrim(), material("Grey", (0.5, 0.5, 0.5), 0.0, 0.8))

        red = UsdGeom.Sphere.Define(stage, "/World/RedSphere")
        red.CreateRadiusAttr(1.0)
        red.AddTranslateOp().Set(Gf.Vec3d(-2.4, 0, 0))
        bind(red.GetPrim(), material("Red", (0.85, 0.1, 0.08), 0.0, 0.5))

        mirror = UsdGeom.Sphere.Define(stage, "/World/MirrorSphere")
        mirror.CreateRadiusAttr(1.1)
        mirror.AddTranslateOp().Set(Gf.Vec3d(0, 0, -1))
        bind(mirror.GetPrim(), material("Mirror", (0.9, 0.9, 0.9), 1.0, 0.02))

        mover = UsdGeom.Cube.Define(stage, "/World/BlueCube")
        mover.CreateSizeAttr(1.6)
        move = mover.AddTranslateOp()
        for t, x in ((0, 1.7), (1, 2.3), (2, 2.9)):
            move.Set(Gf.Vec3d(x, 0, 0.5), t)
        bind(mover.GetPrim(), material("Blue", (0.1, 0.25, 0.9), 0.0, 0.5))

        for name, group, intensity, rotate in (("Key", "key", 3.0, (-45, -30, 0)), ("Fill", "fill", 2.0, (-20, 55, 0))):
            light = UsdLux.DistantLight.Define(stage, "/World/" + name)
            light.CreateIntensityAttr(intensity)
            light.CreateAngleAttr(0.0)
            light.AddRotateXYZOp().Set(Gf.Vec3f(*rotate))
            light.GetPrim().CreateAttribute("inputs:lightgroup", Sdf.ValueTypeNames.String).Set(group)

        camera = UsdGeom.Camera.Define(stage, "/World/Cam")
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 200.0))
        camera.CreateShutterOpenAttr(-0.25)
        camera.CreateShutterCloseAttr(0.25)
        camera.AddTranslateOp().Set(Gf.Vec3d(0, 1.0, 10.0))

        if with_settings:
            settings = UsdRender.Settings.Define(stage, "/Render/Settings")
            stage.SetMetadata("renderSettingsPrimPath", "/Render/Settings")
            settings.CreateCameraRel().SetTargets([camera.GetPath()])
            settings.CreateResolutionAttr(Gf.Vec2i(FORMAT_W, FORMAT_H))
            product = UsdRender.Product.Define(stage, "/Render/Products/main")
            vars_ = []
            for name in SCENE_DEFAULT_VARS:
                var = UsdRender.Var.Define(stage, "/Render/Vars/" + name)
                var.CreateSourceNameAttr(name)
                var.CreateSourceTypeAttr(UsdRender.Tokens.raw)
                vars_.append(var.GetPath())
            product.CreateOrderedVarsRel().SetTargets(vars_)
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

    def utility_knob(settings, suffix):
        for p in settings.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        return None

    def set_format(settings):
        """The project format and the settings prim's resolution, which USDRender renders at."""
        app.addFormat("m285Aovs %dx%d" % (FORMAT_W, FORMAT_H))
        wanted = "%dx%d" % (FORMAT_W, FORMAT_H)
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "m285Aovs" in o), None)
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

    def layer_combo():
        """The viewer's Layer menu, told from its Alpha Channel menu by its tooltip."""
        for c in widgets_of("ComboBox"):
            try:
                if c.isVisible() and LAYER_MENU_TOOLTIP in (c.toolTip() or ""):
                    return hold(c), [str(i) for i in (c.property("natronItems") or [])]
            except RuntimeError:
                continue
        return None, []

    def layer_index(items, name):
        return next((i for i, t in enumerate(items) if t.lower() == name.lower()), None)

    def layer_listed(name):
        return layer_index(layer_combo()[1], name) is not None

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

    area_widths = {}

    def mirror_disc(px, name):
        """The pixels of px, a layer's format area, inside the mirror sphere's inner disc."""
        width = area_widths.get(name)
        if not px or not width:
            return None
        height = len(px) // width
        cx, cy = MIRROR_CENTRE[0] * width, MIRROR_CENTRE[1] * height
        r = MIRROR_INNER_RADIUS * width
        return [p for i, p in enumerate(px) if (i % width - cx) ** 2 + (i // width - cy) ** 2 <= r * r]

    def lit(px):
        return sum(px) > LIT_SUM

    def mean_difference(a, b):
        """Mean absolute channel difference, 0..1, over the pixels lit in either; None if sizes differ."""
        if len(a) != len(b):
            return None
        total, count = 0, 0
        for pa, pb in zip(a, b):
            if lit(pa) or lit(pb):
                total += abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2])
                count += 3
        return total / (255.0 * count) if count else 0.0

    def steady_viewer(viewer, name):
        """A predicate true once the viewer's layer knob is name, its image is current, and the
        format's area has not changed for STEADY_S."""
        seen = []
        since = [0.0]

        def viewer_layer():
            p = viewer.getParam("layer")
            return str(p.getLayer()) if p is not None and hasattr(p, "getLayer") else None

        def settled():
            if viewer_layer() != name:
                return False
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
            return time.time() - since[0] >= STEADY_S

        return settled

    def oiio(args):
        try:
            return subprocess.run(["oiiotool"] + args, capture_output=True, text=True, timeout=60).stdout
        except (OSError, subprocess.SubprocessError):
            return None

    def exr_channels(path):
        out = oiio(["--info", "-v", path])
        if out is None:
            return None
        match = re.search(r"channel list:\s*(.*)", out)
        return [c.strip() for c in match.group(1).split(",")] if match else []

    def channel_max(path, channel):
        out = oiio([path, "--ch", channel, "--printstats"])
        match = re.search(r"Stats Max:\s*([-+0-9.eE]+)", out or "")
        return float(match.group(1)) if match else None

    def crypto_header(path):
        """{id: {key: value}} of the cryptomatte/<id>/<key> attributes of the EXR header."""
        found = {}
        for line in (oiio(["--info", "-v", path]) or "").splitlines():
            match = re.match(r"\s*cryptomatte/([0-9a-f]{7})/(\w+):\s*(.*)", line)
            if match:
                found.setdefault(match.group(1), {})[match.group(2)] = match.group(3)
        return found

    def show_layer(viewer, name):
        """Picks the layer in the viewer's Layer menu, waits for it, and returns (png path, pixels of the format area)."""
        combo, items = layer_combo()
        index = layer_index(items, name)
        if combo is None or index is None:
            return None
        QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
        QApplication.processEvents()
        ok = yield ("until", steady_viewer(viewer, items[index]), RENDER_TIMEOUT_S)
        check(ok, "picking %s in the Layer menu sets the viewer's layer knob and the viewer settles on it" % items[index])
        image = viewer_crop()
        area = format_crop()
        if image is None or area is None:
            check(False, "the viewer and its format area are on screen for %s" % name)
            return None
        path = os.path.join(OUT, "m285-%s.png" % name)
        image.save(path)
        report("SHOT " + path)
        area_widths[name] = (area.width() + 1) // 2
        return pixels(area)

    if not os.path.isdir(OUT):
        os.makedirs(OUT)
    scene_path = os.path.join(OUT, "m285-scene.usda")
    default_path = os.path.join(OUT, "m285-scene-default.usda")
    exr_path = os.path.join(OUT, "m285_utility_aovs.exr")
    build_stage(scene_path, False)
    build_stage(default_path, True)
    if os.path.exists(exr_path):
        os.remove(exr_path)

    read = make("USDRead", 0, 0)
    settings = make("USDRenderSettings", 0, 100)
    render = make("USDRender", 0, 200)
    write = app.createWriter(exr_path)
    require(write is not None, "create a Write")
    write.setPosition(0, 300)
    require(write.getParam("channels") is not None, "the Write has a channels parameter")
    write.getParam("channels").setAll()
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 400)
    viewer.disconnectInput(0)

    def steps():
        section("render")
        read.getParam("filename").setValue(scene_path)
        require(settings.connectInput(0, read), "connect USDRead1 to USDRenderSettings1")
        require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
        require(write.connectInput(0, render), "connect the Write to USDRender1")
        require(choose(settings.getParam("defaultRenderer"), UTILITY_ID), "the settings' Default Renderer lists Natron Utility")
        require(choose(render.getParam("renderer"), UTILITY_ID), "USDRender's Renderer lists Natron Utility")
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
        for suffix, entry in (("RenderMode", "Ray"),):
            knob = utility_knob(settings, suffix)
            require(knob is not None, "the Natron Utility settings have a %s parameter" % suffix)
            require(choose(knob, entry), "%s is %s" % (suffix, entry))
        for suffix, depth in (("ReflectionDepth", 1), ("RefractionDepth", 2)):
            knob = utility_knob(settings, suffix)
            require(knob is not None, "the Natron Utility settings have a %s parameter" % suffix)
            knob.set(depth)
        custom = settings.getParam("customAovs")
        require(custom is not None, "the settings node has a Custom AOVs parameter")
        rows = [[aov, "raw", "", ""] for aov, _ in AOV_LAYERS]
        custom.setTable(rows)
        check(custom.getTable() == rows, "Python authors one Custom AOVs row per AOV (%r)" % custom.getTable())
        yield ("sleep", SETTLE_MS)

        app.renderBlocking(write, FRAME, FRAME)
        wrote = os.path.isfile(exr_path)
        if not wrote:
            for node in (render, settings, write):
                report("NOTE %s: %s" % (node.getScriptName(), node.getPersistentMessage() or ""))
        require(wrote, "the Write wrote " + exr_path)

        channels = exr_channels(exr_path)
        report("NOTE EXR channels %s" % channels)
        require(channels is not None, "oiiotool lists the EXR's channels")
        for _, layer in AOV_LAYERS:
            prefix = layer.lower() if layer != BEAUTY else ""
            check(any((c.lower().startswith(prefix + ".") or (".%s." % prefix) in c.lower()) if prefix else c.upper() in ("R", "G", "B", "A")
                      for c in channels),
                  "the EXR has channels of the %s layer" % layer)
        motion_x = channel_max(exr_path, "motionFwd.X")
        check(motion_x is not None and motion_x > MIN_MOTION_PIXELS,
              "motionFwd.X is positive where the cube moves (max %r pixels, wanted > %.1f)" % (motion_x, MIN_MOTION_PIXELS))

        crypto = crypto_header(exr_path)
        report("NOTE cryptomatte header ids %s" % sorted(crypto))
        expected_id = hashlib.md5(CRYPTO_NAME.encode()).hexdigest()[:7]
        entry = crypto.get(expected_id, {})
        check(bool(crypto), "the EXR header carries cryptomatte/<id>/ attributes")
        for key in ("name", "hash", "conversion", "manifest"):
            check(key in entry, "the header has cryptomatte/%s/%s (id from the MD5 of %s)" % (expected_id, key, CRYPTO_NAME))
        for prim in CRYPTO_PRIMS:
            check(prim in entry.get("manifest", ""), "the Cryptomatte manifest names %s" % prim)

        section("viewer layers")
        reader = app.createReader(exr_path)
        require(reader is not None, "create a Read of the EXR")
        reader.setPosition(300, 300)
        require(viewer.connectInput(0, reader), "connect Viewer1 to the Read")
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        wanted = [layer for _, layer in AOV_LAYERS]
        ok = yield ("until", lambda: all(layer_listed(n) for n in wanted), RENDER_TIMEOUT_S)
        items = layer_combo()[1]
        report("NOTE viewer layer menu %s" % items)
        check(ok, "the viewer's Layer menu lists every layer of the EXR")

        shown = {}
        for layer in wanted:
            shown[layer] = yield from show_layer(viewer, layer)
            if layer == wanted[-1]:
                shot("m285-window.png")
        again = yield from show_layer(viewer, BEAUTY)
        beauty = shown.get(BEAUTY)
        repeat = mean_difference(again, beauty) if again and beauty else None
        check(repeat is not None and repeat < MAX_REPEAT_DIFF,
              "two captures of the beauty differ by only %s (wanted < %.3f)" % ("n/a" if repeat is None else "%.4f" % repeat, MAX_REPEAT_DIFF))

        section("layer differences")
        for layer in wanted:
            if layer == BEAUTY:
                continue
            if layer == "diffuse":
                # Diffuse is most of the beauty here; the metallic mirror sphere has none.
                a, b = mirror_disc(shown.get(layer), layer), mirror_disc(beauty, BEAUTY)
                d = mean_difference(a, b) if a and b else None
                check(d is not None and d > MIN_LAYER_DIFF,
                      "the viewer shows diffuse differently from the beauty over the mirror sphere (mean difference %s over lit pixels, wanted > %.2f)"
                      % ("n/a" if d is None else "%.3f" % d, MIN_LAYER_DIFF))
                continue
            d = mean_difference(shown.get(layer), beauty) if shown.get(layer) and beauty else None
            check(d is not None and d > MIN_LAYER_DIFF,
                  "the viewer shows %s differently from the beauty (mean difference %s over lit pixels, wanted > %.2f)"
                  % (layer, "n/a" if d is None else "%.3f" % d, MIN_LAYER_DIFF))
        d = mean_difference(shown.get("lightgroup_key"), shown.get("lightgroup_fill")) if shown.get("lightgroup_key") and shown.get("lightgroup_fill") else None
        check(d is not None and d > MIN_LAYER_DIFF,
              "the key and fill light groups differ (mean difference %s, wanted > %.2f)" % ("n/a" if d is None else "%.3f" % d, MIN_LAYER_DIFF))

        section("scene default")
        viewer.disconnectInput(0)
        default_read = make("USDRead", 600, 0)
        default_render = make("USDRender", 600, 200)
        default_read.getParam("filename").setValue(default_path)
        require(default_render.connectInput(0, default_read), "connect a second USDRender to a stage with no renderer authored")
        knob = default_render.getParam("renderer")
        require(knob is not None, "the second USDRender has a renderer parameter")
        check(knob.getOption(knob.get()) == "sceneDefault", "its Renderer is Scene Default (index %r of %r)" % (knob.get(), options(knob)))
        require(viewer.connectInput(0, default_render), "connect Viewer1 to the second USDRender")
        ok = yield ("until", lambda: all(layer_listed(n) for n in SCENE_DEFAULT_LAYERS), RENDER_TIMEOUT_S)
        items = layer_combo()[1]
        report("NOTE Scene Default viewer layer menu %s" % items)
        report("NOTE Scene Default USDRender warning %r" % (default_render.getPersistentMessage() or ""))
        if not ok:
            # Tells a spec without N and P from a layer menu that kept the provisional layers.
            viewer.disconnectInput(0)
            yield ("sleep", 500)
            viewer.connectInput(0, default_render)
            relisted = yield ("until", lambda: all(layer_listed(n) for n in SCENE_DEFAULT_LAYERS), RENDER_TIMEOUT_S)
            report("NOTE reconnecting the viewer: N and P listed %s, menu %s" % (relisted, layer_combo()[1]))
        check(ok, "Scene Default with no renderer authored renders the layers only Natron Utility has (menu %r)" % items)
        message = default_render.getPersistentMessage() or ""
        check("error" not in message.lower(), "the Scene Default USDRender carries no error (%r)" % message)
        yield ("sleep", SETTLE_MS)
        image = viewer_crop()
        if image is not None:
            path = os.path.join(OUT, "m285-scene-default.png")
            image.save(path)
            report("SHOT " + path)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
