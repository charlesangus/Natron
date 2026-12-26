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
  - shows the merged result (m286-deep-merge.png) and samples its rendered image in named regions: where the
    green card lies in front of the cube the cube is gone (green, not yellow); a cube-only area outside
    the card still shows the cube; where a semi-transparent card lies in front of the green card, that
    card's colour shows through over the green, less green than the card alone; in the overlap of both
    cards both colours show and green is weakest;
  - inserts a DeepCompact (Max Samples 2) after the render and checks its flattened result
    (m286-deep-compact.png) stays close to the uncompacted flatten, over the whole format area and in
    the three-sample overlap.
The colours are sampled from the nodes' own output, not from the viewer: a Write renders each flatten
to an EXR (Raw colourspace, frame 1), oiiotool dumps its pixels, and every sample position is in that
image's pixel space (found by colour in the same image). The viewer screenshots are only kept for the
user. The 2D card's green in the merge is compared with the same Rectangle flattened through
DeepFromImage and DeepToImage alone, so no absolute brightness is assumed. The relations are between
sampled colours, not exact values. The graph, the EXRs and the screenshots are written to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check
passed.
"""
import os
import re
import struct
import subprocess
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
FORMAT_W = 480
FORMAT_H = 270
FRAME = 1
STEADY_S = 0.75
SETTLE_MS = 700
SAMPLES = 4
UTILITY_ID = "HdNatronUtilityRendererPlugin"
LIT_SUM = 12
# The 2D card sits between the front cards (view depths 7 and 7.5) and the cube (12).
CARD_DEPTH = 9.0
# Sample positions are not derived from the camera: locate_regions finds them in the rendered image itself
# (the EXR of the flat deep render, in its pixel space; every other sampled image has the same format).
# The cube is the yellow band; the front cards lie between its two visible ends, the red one in the left
# three fifths and the blue one in the right three fifths of the cards' span (they overlap in the middle
# fifth: x -2.5..0.5 and -0.5..2.5), at fractions CARD_SPAN of that span.
CARD_SPAN = {"red_front": 0.2, "overlap": 0.5, "blue_front": 0.8}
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
            if opacity < 1.0:
                # The default ior of 1.5 makes a partly transparent card refract, which ends the deep ray
                # after one fragment; "presence" makes it a plain coverage card that the ray passes through.
                surface.CreateInput("opacityMode", Sdf.ValueTypeNames.Token).Set("presence")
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

    class Img(object):
        """An image read from an EXR, with the QImage calls the samplers use: width(), height(), and pixel(x, y)
        as packed 0xRRGGBB of the sRGB-encoded value, rows top to bottom as in the file."""

        def __init__(self, w, h, packed):
            self.w, self.h, self.packed = w, h, packed

        def width(self):
            return self.w

        def height(self):
            return self.h

        def pixel(self, x, y):
            return self.packed[y * self.w + x]

    def encode(v):
        v = min(max(v, 0.0), 1.0)
        v = 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
        return int(round(v * 255))

    read_log = []

    def run_oiio(args):
        """Runs oiiotool; returns stdout, or None after logging the return code and the first stderr lines."""
        try:
            res = subprocess.run(["oiiotool"] + args, capture_output=True, text=True, timeout=120)
        except (OSError, subprocess.SubprocessError) as exc:
            read_log.append("oiiotool %s raised %r" % (" ".join(args[1:]), exc))
            return None
        if res.returncode != 0:
            read_log.append("oiiotool %s rc=%d stderr=%s" % (" ".join(args[1:3]), res.returncode,
                                                             " | ".join((res.stderr or "").splitlines()[:5])))
            return None
        return res.stdout

    def pack(rgb_rows):
        """rgb_rows: iterable of (x, y, r, g, b) floats, y top to bottom."""
        packed = [0] * (FORMAT_W * FORMAT_H)
        seen = 0
        for x, y, r, g, b in rgb_rows:
            if 0 <= x < FORMAT_W and 0 <= y < FORMAT_H:
                packed[y * FORMAT_W + x] = (encode(r) << 16) | (encode(g) << 8) | encode(b)
                seen += 1
        return Img(FORMAT_W, FORMAT_H, packed) if seen else None

    def read_pfm(path):
        tmp = path + ".rgb.pfm"
        if run_oiio([path, "--ch", "R,G,B", "-d", "float", "-o", tmp]) is None:
            return None
        try:
            with open(tmp, "rb") as f:
                data = f.read()
            parts = data.split(None, 4)
            if parts[0] != b"PF":
                read_log.append("pfm: bad magic %r" % parts[0][:8])
                return None
            w, h, scale = int(parts[1]), int(parts[2]), float(parts[3])
            body = data[len(data) - w * h * 12:]
            vals = struct.unpack(("<" if scale < 0 else ">") + "%df" % (w * h * 3), body)
        except (OSError, ValueError, IndexError, struct.error) as exc:
            read_log.append("pfm parse failed: %r" % (exc,))
            return None
        return pack((x, h - 1 - row, vals[i], vals[i + 1], vals[i + 2])
                    for row in range(h) for x in range(w) for i in (3 * (row * w + x),))

    def read_dumpdata(path):
        out = run_oiio([path, "--ch", "R,G,B", "--dumpdata"])
        if out is None:
            return None
        num = r"([-+0-9.eEinfa]+)"
        rx = re.compile(r"\(?\s*(\d+)\s*,\s*(\d+)\s*\)?\s*:?\s*" + num + r"[\s,]+" + num + r"[\s,]+" + num)
        rows = [(int(m.group(1)), int(m.group(2)), float(m.group(3)), float(m.group(4)), float(m.group(5)))
                for m in rx.finditer(out)]
        image = pack(rows)
        if image is None:
            read_log.append("dumpdata: no pixels parsed from %r" % out[:200])
        return image

    def read_exr(path):
        """The EXR's R, G, B as an Img of the project format's size (pixels outside the data window are black),
        or None if oiiotool fails (reasons in read_log)."""
        del read_log[:]
        return read_pfm(path) or read_dumpdata(path)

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

    def sample_at(image, x, y, radius=3):
        """Mean (r, g, b) of the pixels within radius of the pixel (x, y)."""
        return sample(image, (x + 0.5) / image.width(), (y + 0.5) / image.height(), radius)

    def sample_all(image, regions):
        return dict((name, sample_at(image, x, y)) for name, (x, y) in regions.items())

    def rgb(image, x, y):
        p = image.pixel(x, y)
        return (p >> 16) & 255, (p >> 8) & 255, p & 255

    def is_yellow(c):
        return c[0] > 100 and c[1] > 100 and abs(c[0] - c[1]) < 45 and c[2] < min(c[0], c[1]) * 0.6

    def is_green(c):
        return c[1] > 120 and c[0] < 60 and c[1] > c[2] + 60

    def bbox_of(image, test, min_row, min_col):
        """(x0, y0, x1, y1) spanned by rows holding min_row matching pixels and columns holding min_col, or None."""
        rows = [0] * image.height()
        cols = [0] * image.width()
        for y in range(image.height()):
            for x in range(image.width()):
                if test(rgb(image, x, y)):
                    rows[y] += 1
                    cols[x] += 1
        ys = [y for y, n in enumerate(rows) if n >= min_row]
        xs = [x for x, n in enumerate(cols) if n >= min_col]
        return (xs[0], ys[0], xs[-1], ys[-1]) if xs and ys else None

    def run_end(image, y, x, step, test, need=5):
        """First x from x, moving by step along row y, where need pixels in a row fail test."""
        misses = 0
        while 0 <= x < image.width():
            misses = 0 if test(rgb(image, x, y)) else misses + 1
            if misses >= need:
                return x - step * (need - 1)
            x += step
        return x - step

    def locate_regions(image):
        """Sample points (x, y in pixels of image) found from the flat deep render itself: the yellow cube's
        bounding box, the stretch of the cube's middle row between its two visible ends (where the two cards
        lie) and fractions of that stretch. Returns (regions, geometry) or None."""
        box = bbox_of(image, is_yellow, 20, 10)
        if box is None:
            return None
        yx0, yy0, yx1, yy1 = box
        ym = (yy0 + yy1) // 2
        cx0 = run_end(image, ym, yx0, 1, is_yellow)
        cx1 = run_end(image, ym, yx1, -1, is_yellow)
        if cx1 - cx0 < 40:
            return None
        regions = dict((name, (int(round(cx0 + f * (cx1 - cx0))), ym)) for name, f in CARD_SPAN.items())
        stub = (yx0 + cx0) // 2
        regions["card_over_cube"] = (stub, ym)
        regions["cube_only"] = (stub, yy0 + int(0.08 * (yy1 - yy0)))
        return regions, {"cube": box, "cards_x": (cx0, cx1), "mid_row": ym}

    def locate_green(image, regions, geometry):
        """The 2D card's bounding box in the merged image (its fully green pixels), and the two regions that
        depend on it: card_over_cube inside it over the cube's left end, cube_only on the cube above it."""
        box = bbox_of(image, is_green, 20, 10)
        if box is None:
            return None
        gx0, gy0, gx1, gy1 = box
        yx0, yy0, yx1, yy1 = geometry["cube"]
        cx0 = geometry["cards_x"][0]
        out = dict(regions)
        stub = (max(yx0, gx0) + cx0) // 2
        out["card_over_cube"] = (stub, geometry["mid_row"])
        out["cube_only"] = (stub, (yy0 + gy0) // 2)
        return out, box

    def where(regions, name):
        return "at (%d, %d)" % regions[name]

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
        """Connects the viewer to node, waits for it to settle and saves the viewer's screenshot (kept for the
        user, never sampled)."""
        viewer.disconnectInput(0)
        yield ("sleep", 300)
        require(viewer.connectInput(0, node), "connect Viewer1 to %s" % node.getScriptName())
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", steady_viewer(), RENDER_TIMEOUT_S)
        check(ok, "the viewer settles on a lit image of %s" % node.getScriptName())
        image = viewer_crop()
        if image is None:
            check(False, "the viewer is on screen for %s" % node.getScriptName())
            return
        path = os.path.join(OUT, filename)
        image.save(path)
        report("SHOT " + path)

    def render_image(node, name):
        """Renders node's frame FRAME to OUT/name.exr through the Write and returns it as an Img."""
        path = os.path.join(OUT, name + ".exr")
        if os.path.exists(path):
            os.remove(path)
        write.disconnectInput(0)
        require(write.connectInput(0, node), "connect the Write to %s" % node.getScriptName())
        write.getParam("filename").setValue(path)
        app.renderBlocking(write, FRAME, FRAME)
        require(os.path.isfile(path), "the Write wrote " + path, "; ".join(messages(node, write)))
        image = read_exr(path)
        require(image is not None, "oiiotool reads the pixels of " + path, "; ".join(read_log))
        return image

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
    ref_flat = make("DeepToImage", 450, 300)
    compact = make("DeepCompact", -150, 250)
    flat_compact = make("DeepToImage", -300, 350)
    write = app.createWriter(os.path.join(OUT, "m286-flat.exr"))
    require(write is not None, "create a Write")
    write.setPosition(600, 300)
    colourspace = write.getParam("colorspace")
    if colourspace is not None:
        names = [str(o) for o in colourspace.getOptions()]
        if "Raw" in names:
            colourspace.setValue(names.index("Raw"))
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
        require(ref_flat.connectInput(0, from_image), "connect a reference DeepToImage to DeepFromImage alone")
        yield ("sleep", SETTLE_MS)

        yield from view(viewer, flat_render, "m286-deep-flat.png")
        problems = messages(render, settings, flat_render)
        check(not any("error" in p.lower() for p in problems), "the deep render and its DeepToImage carry no error (%r)" % problems)
        flat_area = render_image(flat_render, "m286-flat-render")
        flat_pixels = pixels(flat_area)
        located = locate_regions(flat_area)
        require(located is not None, "the yellow cube and the cards' span are found in the deep render (area %dx%d)"
                % (flat_area.width(), flat_area.height()))
        regions, geometry = located
        report("NOTE located in the %dx%d area: %s, positions %s" % (flat_area.width(), flat_area.height(), geometry, regions))
        f = sample_all(flat_area, regions)
        report("NOTE deep render alone: %s" % dict((k, fmt(c)) for k, c in f.items()))
        cube = f["cube_only"]
        check(cube[0] > MIN_STEP and cube[1] > MIN_STEP and cube[0] > cube[2] + MIN_STEP and cube[1] > cube[2] + MIN_STEP,
              "the deep render shows the opaque yellow cube where nothing is in front of it %s %s" % (fmt(cube), where(regions, "cube_only")))
        check(f["red_front"][0] > f["red_front"][2] + MIN_STEP and f["red_front"][0] > cube[0] - MIN_STEP and f["red_front"][1] < cube[1] - MIN_STEP,
              "the red card over the cube shows red through it, less green than the cube alone %s vs %s %s" % (fmt(f["red_front"]), fmt(cube), where(regions, "red_front")))
        check(f["blue_front"][2] > cube[2] + MIN_STEP and f["blue_front"][0] < cube[0] - MIN_STEP,
              "the blue card over the cube adds blue and loses red %s vs %s %s" % (fmt(f["blue_front"]), fmt(cube), where(regions, "blue_front")))
        check(f["overlap"][2] > f["red_front"][2] + MIN_STEP and f["overlap"][0] > f["blue_front"][0] + MIN_STEP,
              "where the cards overlap blue exceeds the red-card-only blue and red exceeds the blue-card-only red: overlap %s %s, red card only %s %s, blue card only %s %s"
              % (fmt(f["overlap"]), where(regions, "overlap"), fmt(f["red_front"]), where(regions, "red_front"),
                 fmt(f["blue_front"]), where(regions, "blue_front")))

        section("merge with a 2D card")
        yield from view(viewer, flat_merge, "m286-deep-merge.png")
        problems = messages(merge, from_image, card, flat_merge)
        check(not any("error" in p.lower() for p in problems), "DeepMerge, DeepFromImage and DeepToImage carry no error (%r)" % problems)
        merged_area = render_image(flat_merge, "m286-flat-merge")
        reference = render_image(ref_flat, "m286-flat-card")
        found = locate_green(merged_area, regions, geometry)
        require(found is not None, "the green 2D card is found in the merged image")
        mregions, green_box = found
        report("NOTE green card box %s, merge positions %s" % (green_box, mregions))
        m = sample_all(merged_area, mregions)
        report("NOTE merged: %s" % dict((k, fmt(c)) for k, c in m.items()))
        green = m["card_over_cube"]
        card_alone = sample_at(reference, *mregions["card_over_cube"])
        report("NOTE the 2D card alone, flattened, at the same position: %s" % fmt(card_alone))
        check(is_green(card_alone) and max(abs(a - b) for a, b in zip(green, card_alone)) < MIN_STEP,
              "the card in front of the opaque cube hides it and shows its own colour %s, as the card alone %s %s"
              % (fmt(green), fmt(card_alone), where(mregions, "card_over_cube")))
        check(m["cube_only"][0] > MIN_STEP and m["cube_only"][0] > m["cube_only"][2] + MIN_STEP and m["cube_only"][1] > m["cube_only"][2] + MIN_STEP,
              "outside the card the cube still shows %s %s" % (fmt(m["cube_only"]), where(mregions, "cube_only")))
        check(m["cube_only"][0] > green[0] + MIN_STEP, "cube-only area has more red than the card over the cube %s vs %s %s %s"
              % (fmt(m["cube_only"]), fmt(green), where(mregions, "cube_only"), where(mregions, "card_over_cube")))
        red = m["red_front"]
        over_red = f["red_front"]
        over_blue = f["blue_front"]
        check(red[0] > green[0] + MIN_STEP and red[1] >= green[1] / 2.0 and max(abs(a - b) for a, b in zip(red, over_red)) > MIN_STEP,
              "the red card in front of the 2D card tints it red, still lets green through and differs from the red card over the cube: "
              "tinted %s %s, reference green %s %s, red card over the cube %s %s"
              % (fmt(red), where(mregions, "red_front"), fmt(green), where(mregions, "card_over_cube"), fmt(over_red), where(regions, "red_front")))
        blue = m["blue_front"]
        check(blue[2] > green[2] + MIN_STEP and blue[1] >= green[1] / 2.0 and max(abs(a - b) for a, b in zip(blue, over_blue)) > MIN_STEP,
              "the blue card in front of the 2D card tints it blue, still lets green through and differs from the blue card over the cube: "
              "tinted %s %s, reference green %s %s, blue card over the cube %s %s"
              % (fmt(blue), where(mregions, "blue_front"), fmt(green), where(mregions, "card_over_cube"), fmt(over_blue), where(regions, "blue_front")))
        both = m["overlap"]
        check(both[0] > green[0] + MIN_STEP // 2 and both[2] > green[2] + MIN_STEP // 2,
              "in the overlap both cards' colours show over the 2D card %s %s" % (fmt(both), where(mregions, "overlap")))
        check(both[1] < red[1] and both[1] < blue[1] and both[1] > 0,
              "in the overlap the 2D card's green is weakest (%.0f vs %.0f and %.0f) %s" % (both[1], red[1], blue[1], where(mregions, "overlap")))
        check(both[2] < blue[2] - 10,
              "the red card in front of the blue one attenuates the blue behind it (%.0f vs %.0f) %s" % (both[2], blue[2], where(mregions, "overlap")))

        section("compaction")
        compact.getParam("maxSamples").setValue(2)
        compact.getParam("mergeDistance").setValue(0.0)
        require(compact.connectInput(0, render), "connect DeepCompact to the deep USDRender")
        require(flat_compact.connectInput(0, compact), "connect a DeepToImage to DeepCompact")
        yield from view(viewer, flat_compact, "m286-deep-compact.png")
        problems = messages(compact, flat_compact)
        check(not any("error" in p.lower() for p in problems), "DeepCompact carries no error (%r)" % problems)
        compact_area = render_image(flat_compact, "m286-flat-compact")
        compact_pixels = pixels(compact_area)
        c = sample_all(compact_area, regions)
        d = mean_difference(compact_pixels, flat_pixels)
        check(d is not None and d < MAX_COMPACT_DIFF,
              "Max Samples 2 flattens close to the uncompacted render (mean difference %s over lit pixels, wanted < %.2f)"
              % ("n/a" if d is None else "%.4f" % d, MAX_COMPACT_DIFF))
        for name in ("overlap", "red_front", "blue_front", "cube_only"):
            worst = max(abs(a - b) for a, b in zip(c[name], f[name]))
            check(worst < MAX_COMPACT_OVERLAP,
                  "compacted and uncompacted agree in %s (%s vs %s) %s" % (name, fmt(c[name]), fmt(f[name]), where(regions, name)))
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
