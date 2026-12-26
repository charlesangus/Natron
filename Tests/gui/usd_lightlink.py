"""USDLightLink end to end: what its links do to a render, and its rule panel.

Scene (written with pxr into $NATRON_GUI_TEST_OUT): a camera looking down at a ground card, two spheres
side by side and one distant light. Graph: USDRead into USDLightLink into USDRenderSettings into USDRender
into a Write (PNG), a second chain without the link node (USDRead into its own settings, USDRender and
Write) for the reference render, and a USDWrite on the link node to read the authored links back with pxr.
Pixels are measured from the PNGs at points projected from the scene's own geometry (the camera's frustum, the
spheres' centres, the light's direction and the ground height). Every expected value is read from the
reference render without links; the linked output is never its own yardstick. Natron
Utility is rendered always (CPU, honours links) and Cycles when the build has it. One screenshot per state
goes to $NATRON_GUI_TEST_OUT:
  1. usd_lightlink-1-scene.png: both spheres and the light go into the 3D viewer and into USDRender; with no
     rule the linked render equals the reference and no link is authored.
  2. usd_lightlink-2-include.png: a rule including sphere A: B goes dark, A is unchanged.
  3. usd_lightlink-3-rows.png: Add After, then a second row, then an Excludes edit on the first row, then Remove
     on the first row, then Remove on the last. Read from the authored stage (membership of each link) and from pixels.
  4. usd_lightlink-4-shadow.png: a Shadow Link rule keeping only B as a caster: A's shadow leaves the ground,
     B's stays, and the ground and both spheres stay lit.
  5. usd_lightlink-5-prim-centric.png: a Prim-Centric rule on B: B goes dark, A and the ground are unchanged.
  6. usd_lightlink-6-collection.png: a collection row, named by a rule as %name.
  7. usd_lightlink-7-warnings.png: the node's warning names Storm among the renderers that ignore the
     links, and a pattern matching nothing says so.
  8. usd_lightlink-8-panel.png: the panel at 1920x1080 with five rule rows fits the screen or scrolls, and
     every row's labels and buttons can be brought fully into view.
A failed check does not end the run; later states still run.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Exit status 0 only if every check passed.
"""
import math
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 120.0
STEADY_S = 0.75
SETTLE_MS = 500
WIDTH = 480
HEIGHT = 270
UTILITY_ID = "HdNatronUtilityRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
CAMERA = "/World/Cam"
KEY = "/World/Key"
SPHERE_A = "/World/SphereA"
SPHERE_B = "/World/SphereB"
GROUND = "/World/Ground"
CAMERA_POSITION = (0.0, 6.0, 10.0)
SPHERE_RADIUS = 0.8
SPHERE_A_CENTRE = (-2.0, 0.0, 0.0)
SPHERE_B_CENTRE = (2.0, 0.0, 0.0)
GROUND_HEIGHT = -1.5
GROUND_SPOT = (0.0, GROUND_HEIGHT, 3.0)
# The direction the light travels in.
LIGHT_DIRECTION = (0.8, -0.7, -0.1)
LIGHT_INTENSITY = 3.0
PATCH_RADIUS = 2
# On the 0..255 scale of the PNG a point counts as lit above this in the reference render.
MIN_LIT = 25.0
# A point is dark when it keeps less than this share of its reference; a shadow is a shadow when
# the reference keeps less than SHADOW_SHARE of the lit ground there.
DARK_SHARE = {UTILITY_ID: 0.25, CYCLES_ID: 0.35}
SHADOW_SHARE = 0.6
# Levels and share of the reference two renders may differ by and still count as equal.
TOLERANCE = {UTILITY_ID: (6.0, 0.04), CYCLES_ID: (12.0, 0.15)}
CYCLES_SAMPLES = 32
LIGHT_LINK = "lightLink"
SHADOW_LINK = "shadowLink"
ROW_STEMS = ("Enable", "Light", "Includes", "Excludes", "Type", "Prim-Centric")
LABEL_PATTERN = re.compile(r"^(Enable|Light|Includes|Excludes|Type|Prim-Centric)(\s*\d+)?\s*:?$")
ADD_AFTER_TIP = "Inserts a row"
REMOVE_TIP = "Removes this row"
PANEL_ROWS = 5

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QScrollArea, QTabBar
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, Vt

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section

    STAGE_PATH = os.path.join(OUT, "usd_lightlink-scene.usda")

    def build_stage(path):
        stage = Usd.Stage.CreateNew(path)
        UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
        world = UsdGeom.Xform.Define(stage, "/World")
        stage.SetDefaultPrim(world.GetPrim())

        camera = UsdGeom.Camera.Define(stage, CAMERA)
        camera.CreateFocalLengthAttr(24.0)
        camera.CreateHorizontalApertureAttr(36.0)
        camera.CreateVerticalApertureAttr(20.25)
        camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 200.0))
        pitch = -math.degrees(math.atan2(CAMERA_POSITION[1], CAMERA_POSITION[2]))
        placement = UsdGeom.Xformable(camera.GetPrim())
        placement.AddTranslateOp().Set(Gf.Vec3d(*CAMERA_POSITION))
        placement.AddRotateXYZOp().Set(Gf.Vec3f(pitch, 0.0, 0.0))

        def colour(prim, rgb):
            UsdGeom.Gprim(prim).CreateDisplayColorPrimvar().Set(Vt.Vec3fArray([Gf.Vec3f(*rgb)]))

        ground = UsdGeom.Mesh.Define(stage, GROUND)
        ground.CreateSubdivisionSchemeAttr("none")
        ground.CreateFaceVertexCountsAttr([4])
        ground.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
        ground.CreatePointsAttr([Gf.Vec3f(-12, GROUND_HEIGHT, 8), Gf.Vec3f(12, GROUND_HEIGHT, 8),
                                 Gf.Vec3f(12, GROUND_HEIGHT, -8), Gf.Vec3f(-12, GROUND_HEIGHT, -8)])
        ground.CreateDoubleSidedAttr(True)
        colour(ground.GetPrim(), (0.4, 0.4, 0.4))

        for path_, centre in ((SPHERE_A, SPHERE_A_CENTRE), (SPHERE_B, SPHERE_B_CENTRE)):
            sphere = UsdGeom.Sphere.Define(stage, path_)
            sphere.CreateRadiusAttr(SPHERE_RADIUS)
            UsdGeom.Xformable(sphere.GetPrim()).AddTranslateOp().Set(Gf.Vec3d(*centre))
            colour(sphere.GetPrim(), (0.6, 0.6, 0.6))

        light = UsdLux.DistantLight.Define(stage, KEY)
        light.CreateIntensityAttr(LIGHT_INTENSITY)
        light.CreateAngleAttr(0.0)
        aim = Gf.Rotation(Gf.Vec3d(0, 0, -1), Gf.Vec3d(*LIGHT_DIRECTION).GetNormalized())
        UsdGeom.Xformable(light.GetPrim()).AddTransformOp().Set(Gf.Matrix4d(aim, Gf.Vec3d(0, 0, 0)))
        stage.GetRootLayer().Save()
        return stage

    scene = build_stage(STAGE_PATH)
    frustum = UsdGeom.Camera(scene.GetPrimAtPath(CAMERA)).GetCamera(Usd.TimeCode.Default()).frustum
    view_matrix = frustum.ComputeViewMatrix()
    projection_matrix = frustum.ComputeProjectionMatrix()
    light_direction = Gf.Vec3d(*LIGHT_DIRECTION).GetNormalized()

    def to_pixel(point):
        ndc = projection_matrix.Transform(view_matrix.Transform(Gf.Vec3d(*point)))
        return ((ndc[0] + 1.0) / 2.0 * WIDTH, (1.0 - ndc[1]) / 2.0 * HEIGHT)

    def lit_point(centre):
        """The sphere's surface point facing halfway between the light and the camera. The point facing the light
        itself lies so near the outline that a patch there takes in the ground behind it."""
        to_camera = (Gf.Vec3d(*CAMERA_POSITION) - Gf.Vec3d(*centre)).GetNormalized()
        normal = (to_camera - light_direction).GetNormalized()
        return tuple(c + SPHERE_RADIUS * n for c, n in zip(centre, normal))

    def shadow_point(centre):
        """Where the ray from the sphere's centre along the light's travel meets the ground."""
        travel = (centre[1] - GROUND_HEIGHT) / -light_direction[1]
        return tuple(c + travel * d for c, d in zip(centre, light_direction))

    POINTS = {
        "A": to_pixel(lit_point(SPHERE_A_CENTRE)),
        "B": to_pixel(lit_point(SPHERE_B_CENTRE)),
        "ground": to_pixel(GROUND_SPOT),
        "shadow A": to_pixel(shadow_point(SPHERE_A_CENTRE)),
        "shadow B": to_pixel(shadow_point(SPHERE_B_CENTRE)),
    }

    # A child widget's wrapper dies with its parent's; widgets found once are held.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def options(param):
        return [str(o) for o in param.getOptions()]

    def normalised(text):
        return re.sub(r"[^a-z0-9]", "", text.lower())

    def choose(param, wanted):
        names = [normalised(o) for o in options(param)]
        if normalised(wanted) not in names:
            return False
        param.set(names.index(normalised(wanted)))
        return True

    read = make("USDRead", 0, 0)
    link = make("USDLightLink", 0, 100)
    settings = make("USDRenderSettings", 0, 200)
    render = make("USDRender", 0, 300)
    write = app.createWriter(os.path.join(OUT, "usd_lightlink-linked.png"))
    require(write is not None, "create a Write")
    write.setPosition(0, 400)
    probe = make("USDWrite", 300, 100)
    ref_settings = make("USDRenderSettings", 300, 200)
    ref_render = make("USDRender", 300, 300)
    ref_write = app.createWriter(os.path.join(OUT, "usd_lightlink-reference.png"))
    require(ref_write is not None, "create a reference Write")
    ref_write.setPosition(300, 400)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(600, 300)
    probe.getParam("exportMode").setValue(2)

    counter = [0]
    references = {}

    def utility_knob(node, suffix):
        for p in node.getParams():
            name = str(p.getScriptName())
            if name.lower().startswith("natronutility") and name.endswith(suffix):
                return p
        return None

    def available_delegates():
        ids = [i.lower() for i in options(settings.getParam("defaultRenderer"))]
        found = []
        for label, delegate in (("Cycles", CYCLES_ID), ("Natron Utility", UTILITY_ID)):
            if delegate.lower() in ids:
                found.append((label, delegate))
            else:
                report("NOTE %s is not available in this build (%r); its checks are skipped" % (label, ids))
        return found

    def use_delegate(delegate):
        for node in (settings, ref_settings):
            choose(node.getParam("defaultRenderer"), delegate)

    def png_of(writer, tag):
        counter[0] += 1
        path = os.path.join(OUT, "usd_lightlink-%s-%d.png" % (tag, counter[0]))
        writer.getParam("filename").setValue(path)
        app.renderBlocking(writer, 1, 1)
        image = QImage(path) if os.path.isfile(path) else None
        if image is None or image.isNull():
            report("NOTE the Write produced no readable image at " + path)
            return None
        check((image.width(), image.height()) == (WIDTH, HEIGHT),
              "%s is %dx%d (got %dx%d)" % (os.path.basename(path), WIDTH, HEIGHT, image.width(), image.height()))
        return image

    def reference_of(label, delegate):
        if delegate not in references:
            references[delegate] = png_of(ref_write, "reference-" + label.replace(" ", ""))
        return references[delegate]

    def luminance(image, name):
        """The mean grey, 0 to 255, of the patch around a named point."""
        if image is None:
            return None
        cx = int(round(POINTS[name][0]))
        cy = int(round(POINTS[name][1]))
        total = 0.0
        count = 0
        for y in range(cy - PATCH_RADIUS, cy + PATCH_RADIUS + 1):
            for x in range(cx - PATCH_RADIUS, cx + PATCH_RADIUS + 1):
                if 0 <= x < image.width() and 0 <= y < image.height():
                    c = image.pixelColor(x, y)
                    total += (c.red() + c.green() + c.blue()) / 3.0
                    count += 1
        return total / count if count else None

    def renders(tag, delegates):
        """(label, delegate, reference image, linked image) for each delegate, Utility last so the
        viewer is left on it."""
        for label, delegate in delegates:
            use_delegate(delegate)
            yield label, delegate, reference_of(label, delegate), png_of(write, tag + "-" + label.replace(" ", ""))

    def tolerance(delegate, expected):
        levels, share = TOLERANCE[delegate]
        return max(levels, share * expected)

    def same_as_reference(context, delegate, ref, img, name):
        expected, got = luminance(ref, name), luminance(img, name)
        if expected is None or got is None:
            return check(False, "%s: the %s point can be read from both images" % (context, name))
        ok = expected >= MIN_LIT
        check(ok, "%s: the reference is lit at %s (%.1f of 255, needs %.0f)" % (context, name, expected, MIN_LIT))
        return check(abs(got - expected) <= tolerance(delegate, expected) and ok,
                     "%s: %s keeps its reference level (%.1f against %.1f)" % (context, name, got, expected))

    def dark_against_reference(context, delegate, ref, img, name):
        expected, got = luminance(ref, name), luminance(img, name)
        if expected is None or got is None:
            return check(False, "%s: the %s point can be read from both images" % (context, name))
        ok = expected >= MIN_LIT
        check(ok, "%s: the reference is lit at %s (%.1f of 255, needs %.0f)" % (context, name, expected, MIN_LIT))
        return check(got <= DARK_SHARE[delegate] * expected and ok,
                     "%s: %s goes dark (%.1f, reference %.1f, at most %.0f%% of it)"
                     % (context, name, got, expected, DARK_SHARE[delegate] * 100))

    def shadow_as_reference(context, delegate, ref, img, name):
        """The scene has a single light, so a shadow is dark in the reference, and black in some renderers."""
        ground, expected, got = luminance(ref, "ground"), luminance(ref, name), luminance(img, name)
        if ground is None or expected is None or got is None:
            return check(False, "%s: the ground and the %s point can be read from both images" % (context, name))
        ok = ground >= MIN_LIT and expected <= SHADOW_SHARE * ground
        check(ok, "%s: the reference has %s (%.1f, lit ground %.1f)" % (context, name, expected, ground))
        return check(abs(got - expected) <= tolerance(delegate, expected) and ok,
                     "%s: %s keeps its reference level (%.1f against %.1f)" % (context, name, got, expected))

    def settle_patches(context, delegate, ref, img, lit, dark, shadows=()):
        for name in lit:
            same_as_reference(context, delegate, ref, img, name)
        for name in dark:
            dark_against_reference(context, delegate, ref, img, name)
        for name in shadows:
            shadow_as_reference(context, delegate, ref, img, name)

    def has_settings_format(node):
        fmt = node.getOutputFormat(1, 0)
        return (fmt.x1, fmt.y1, fmt.width(), fmt.height()) == (0, 0, WIDTH, HEIGHT)

    def row(light, includes="", excludes="", type_=LIGHT_LINK, reversed_=False, enable=True):
        return {"light": light, "includes": includes, "excludes": excludes, "type": type_,
                "reversed": reversed_, "enable": enable}

    def set_count(name, stem, wanted):
        link.getParam(name).setValue(wanted)

        def settled():
            have = link.getParam("%s%d" % (stem, wanted)) is not None if wanted else True
            return have and link.getParam("%s%d" % (stem, wanted + 1)) is None

        ok = yield ("until", settled, POLL_TIMEOUT_S)
        return check(ok, "%s becomes %d within %g s" % (name, wanted, POLL_TIMEOUT_S))

    def write_rows(rows):
        for i, r in enumerate(rows, 1):
            link.getParam("enable%d" % i).setValue(r["enable"])
            link.getParam("light%d" % i).setValue(r["light"])
            link.getParam("includes%d" % i).setValue(r["includes"])
            link.getParam("excludes%d" % i).setValue(r["excludes"])
            check(choose(link.getParam("type%d" % i), r["type"]),
                  "row %d: Type offers %s (%r)" % (i, r["type"], options(link.getParam("type%d" % i))))
            link.getParam("reversed%d" % i).setValue(r["reversed"])

    def set_rules(rows, collections=()):
        yield from set_count("collectionCount", "collectionName", len(collections))
        yield from set_count("ruleCount", "light", len(rows))
        for i, (prim, name, includes, excludes) in enumerate(collections, 1):
            link.getParam("collectionPrim%d" % i).setValue(prim)
            link.getParam("collectionName%d" % i).setValue(name)
            link.getParam("collectionIncludes%d" % i).setValue(includes)
            link.getParam("collectionExcludes%d" % i).setValue(excludes)
        write_rows(rows)

    def read_stage():
        """(stage, path) of the link node's output flattened to a fresh .usda; the stage is None when
        nothing was written, which a poll retries rather than fails on."""
        counter[0] += 1
        path = os.path.join(OUT, "usd_lightlink-stage-%d.usda" % counter[0])
        probe.disconnectInput(0)
        if not probe.connectInput(0, link):
            return None, path
        probe.getParam("filename").setValue(path)
        app.renderBlocking(probe, 1, 1)
        if not os.path.isfile(path):
            return None, path
        return Usd.Stage.Open(path), path

    def link_query(stage, kind):
        light = stage.GetPrimAtPath(KEY)
        if not light:
            return None
        api = UsdLux.LightAPI(light)
        collection = api.GetLightLinkCollectionAPI() if kind == LIGHT_LINK else api.GetShadowLinkCollectionAPI()
        return collection.ComputeMembershipQuery()

    def membership(stage, kind, path):
        query = link_query(stage, kind)
        return None if query is None else bool(query.IsPathIncluded(Sdf.Path(path)))

    def check_membership(context, stage, kind, expected):
        """expected maps a prim path to whether the light's link of that kind holds it."""
        if stage is None:
            return check(False, "%s: the stage can be read" % context)
        got = dict((p, membership(stage, kind, p)) for p in expected)
        return check(got == expected, "%s: the %s of %s holds %r (got %r)" % (context, kind, KEY, expected, got))

    def link_authored(stage, kind):
        """None when the stage has no light at KEY, so a missing light never reads as an unauthored link."""
        light = stage.GetPrimAtPath(KEY)
        if not light:
            return None
        prefix = "collection:%s:" % kind
        for name in ("includes", "excludes"):
            rel = light.GetRelationship(prefix + name)
            if rel and rel.HasAuthoredTargets():
                return True
        root = light.GetAttribute(prefix + "includeRoot")
        return bool(root) and root.HasAuthoredValue()

    def stage_when(context, what, holds):
        """The knobs take an edit before the stage is composed again, so the stage is read until it shows
        the edit. Every holds() differs from what the stage held before its edit; otherwise a stage read
        before the edit would satisfy it."""
        seen = {"stage": None, "path": None}

        def shown():
            QApplication.processEvents()
            stage, path = read_stage()
            if seen["path"] is not None and os.path.isfile(seen["path"]):
                os.remove(seen["path"])
            seen["stage"], seen["path"] = stage, path
            return stage is not None and bool(holds(stage))

        ok = yield ("until", shown, POLL_TIMEOUT_S)
        check(ok, "%s: the stage shows %s within %g s" % (context, what, POLL_TIMEOUT_S))
        return seen["stage"]

    def membership_is(kind, expected):
        return lambda stage: dict((p, membership(stage, kind, p)) for p in expected) == expected

    def unauthored(*kinds):
        return lambda stage: all(link_authored(stage, k) is False for k in kinds)

    def check_unauthored(context, stage, kinds, what):
        if stage is None:
            return check(False, "%s: the stage can be read" % context)
        got = [link_authored(stage, k) for k in kinds]
        return check(all(g is False for g in got), "%s: %s (authored %r, None for no %s)" % (context, what, got, KEY))

    def viewer_widget(class_name):
        views = [w for w in gt.widgets_of(class_name) if w.isVisible()]
        return hold(views[0]) if views else None

    def widget_image(class_name):
        w = viewer_widget(class_name)
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(origin.x(), origin.y(), w.width(), w.height())

    def brightest(image):
        best = 0
        for y in range(0, image.height(), 8):
            for x in range(0, image.width(), 8):
                c = image.pixelColor(x, y)
                best = max(best, c.red(), c.green(), c.blue())
        return best

    def steady(class_name):
        """Steps that wait until the widget's pixels stay unchanged for STEADY_S and are not black."""
        seen = {"image": None, "since": 0.0}

        def settled():
            image = widget_image(class_name)
            now = time.time()
            if image is None or brightest(image) < 30:
                seen["image"] = None
                return False
            if seen["image"] is None or image != seen["image"]:
                seen["image"], seen["since"] = image, now
                return False
            return now - seen["since"] >= STEADY_S

        return (yield ("until", settled, RENDER_TIMEOUT_S))

    def show_render(name):
        """Shows the USDRender in the viewer, and saves the screen once its picture holds still."""
        viewer.disconnectInput(0)
        viewer.connectInput(0, render)
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        check(ok, "%s: the viewer is up" % name)
        ok = yield from steady("ViewerGL")
        check(ok, "%s: the viewer's picture settles within %g s" % (name, RENDER_TIMEOUT_S))
        gt.shot(name)
        viewer.disconnectInput(0)

    def scene_drawn():
        v = viewer_widget("SceneViewport")
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def message_of(node):
        return str(node.getPersistentMessage() or "")

    def wait_message(predicate):
        ok = yield ("until", lambda: predicate(message_of(link)), POLL_TIMEOUT_S)
        return ok

    def press(name):
        button = link.getParam(name)
        if not check(button is not None, "the node has a %s button" % name):
            return False
        button.trigger()
        return True

    def guarded(name, generator):
        try:
            yield from generator
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def node_graph_view():
        graphs = [hold(g) for g in gt.widgets_of("NodeGraph")]
        for graph in graphs:
            if graph.isVisible():
                return graph
        # A finished render leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = hold(graph.parentWidget())
            while pane is not None and gt.class_name(pane) != "TabWidget":
                pane = hold(pane.parentWidget())
            bars = pane.findChildren(QTabBar) if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        return None

    def state_scene(delegates):
        section("1 scene in the viewer and the render")
        yield from set_rules([])
        require(link.connectInput(0, read), "connect USDLightLink to USDRead")
        require(settings.connectInput(0, link), "connect USDRenderSettings to USDLightLink")
        require(render.connectInput(0, settings), "connect USDRender to USDRenderSettings")
        require(write.connectInput(0, render), "connect the Write to USDRender")
        require(ref_settings.connectInput(0, read), "connect the reference USDRenderSettings to USDRead")
        require(ref_render.connectInput(0, ref_settings), "connect the reference USDRender to its settings")
        require(ref_write.connectInput(0, ref_render), "connect the reference Write to its USDRender")
        viewer.disconnectInput(0)
        read.getParam("filename").setValue(STAGE_PATH)
        for node in (settings, ref_settings):
            ok = yield ("until", lambda n=node: CAMERA in options(n.getParam("camera")), POLL_TIMEOUT_S)
            require(ok, "the settings' Camera menu lists " + CAMERA)
            require(choose(node.getParam("camera"), CAMERA), "pick the camera")
            node.getParam("NatronParamFormatSize").set(WIDTH, HEIGHT)
            samples = node.getParam("cyclesSamples")
            if samples is not None:
                samples.set(CYCLES_SAMPLES)
            adaptive = node.getParam("cyclesUseAdaptiveSampling")
            if adaptive is not None:
                adaptive.set(False)
            device, mode = utility_knob(node, "Device"), utility_knob(node, "RenderMode")
            if device is not None:
                choose(device, "CPU")
            if mode is not None:
                choose(mode, "Ray")
        for name, point in sorted(POINTS.items()):
            check(0 <= point[0] < WIDTH and 0 <= point[1] < HEIGHT,
                  "the %s point projects into the %dx%d frame (%.0f, %.0f)" % (name, WIDTH, HEIGHT, point[0], point[1]))

        yield ("sleep", SETTLE_MS)
        require(viewer.connectInput(0, link), "connect the Viewer to USDLightLink")
        ok = yield ("until", scene_drawn, RENDER_TIMEOUT_S)
        check(ok, "the 3D viewer draws the scene within %g s" % RENDER_TIMEOUT_S)
        ok = yield from steady("SceneViewport")
        check(ok, "the 3D view settles within %g s" % RENDER_TIMEOUT_S)
        gt.shot("usd_lightlink-1-scene.png")
        viewer.disconnectInput(0)

        stage = yield from stage_when("1", "no link", unauthored(LIGHT_LINK, SHADOW_LINK))
        check_unauthored("1", stage, (LIGHT_LINK, SHADOW_LINK), "with no rule, no link is authored on " + KEY)
        # A USDRender gives the project's format until it has read its settings, and a Write rendered
        # before then keeps that size.
        for node, name in ((render, "linked"), (ref_render, "reference")):
            ok = yield ("until", lambda n=node: has_settings_format(n), POLL_TIMEOUT_S)
            check(ok, "the %s USDRender takes the settings' %dx%d within %g s" % (name, WIDTH, HEIGHT, POLL_TIMEOUT_S))
        for label, delegate, ref, img in renders("none", delegates):
            context = "1 %s" % label
            if ref is None or img is None:
                check(False, "%s: both renders are readable" % context)
                continue
            settle_patches(context, delegate, ref, img, ("A", "B", "ground"), (), ("shadow A", "shadow B"))
        use_delegate(UTILITY_ID)

    def state_include(delegates):
        section("2 a rule including one sphere")
        yield from set_rules([row(KEY, includes=SPHERE_A)])
        expected = {SPHERE_A: True, SPHERE_B: False, GROUND: False}
        stage = yield from stage_when("2", "the rule", membership_is(LIGHT_LINK, expected))
        check_membership("2", stage, LIGHT_LINK, expected)
        for label, delegate, ref, img in renders("include", delegates):
            context = "2 %s" % label
            if ref is None or img is None:
                check(False, "%s: both renders are readable" % context)
                continue
            settle_patches(context, delegate, ref, img, ("A",), ("B",))
            report("NOTE %s: the ground, which the rule leaves unlit, reads %s against %s in the reference"
                   % (context, luminance(img, "ground"), luminance(ref, "ground")))
        yield from show_render("usd_lightlink-2-include.png")

    def rows_of_link():
        count = link.getParam("ruleCount").getValue()
        return count, [(str(link.getParam("light%d" % i).getValue()), str(link.getParam("includes%d" % i).getValue()),
                        str(link.getParam("excludes%d" % i).getValue())) for i in range(1, count + 1)]

    def state_rows(delegates):
        section("3 row buttons")
        # Unlike state 2's rule, so that the first wait needs this rule to reach the stage.
        yield from set_rules([row(KEY, includes=SPHERE_B)])

        def pixels(step, lit, dark):
            for label, delegate, ref, img in renders("rows-" + step, delegates):
                context = "3 %s %s" % (step, label)
                if ref is None or img is None:
                    check(False, "%s: both renders are readable" % context)
                    continue
                settle_patches(context, delegate, ref, img, lit, dark)

        def settled(step, a, b):
            expected = {SPHERE_A: a, SPHERE_B: b, GROUND: False}
            stage = yield from stage_when("3 " + step, "the edit", membership_is(LIGHT_LINK, expected))
            check_membership("3 " + step, stage, LIGHT_LINK, expected)

        yield from settled("first row", False, True)

        if press("addAfter1"):
            ok = yield ("until", lambda: link.getParam("light2") is not None, POLL_TIMEOUT_S)
            check(ok, "Add After brings a second row within %g s" % POLL_TIMEOUT_S)
            count, rows = rows_of_link()
            check(count == 2, "Add After makes the Rule Count 2 (got %r)" % count)
            if ok:
                check(rows[0] == (KEY, SPHERE_B, "") and rows[1] == ("", "", ""),
                      "the first row keeps its values and the new row has defaults (%r)" % (rows,))
                link.getParam("light2").setValue(KEY)
                link.getParam("includes2").setValue(SPHERE_A)
        yield from settled("second row", True, True)
        pixels("two-rows", ("A", "B"), ())

        link.getParam("excludes1").setValue(SPHERE_A)
        yield from settled("excludes edited", False, True)
        pixels("excludes", ("B",), ("A",))

        if press("remove1"):
            ok = yield ("until", lambda: link.getParam("light2") is None, POLL_TIMEOUT_S)
            check(ok, "Remove on the first row leaves one row within %g s" % POLL_TIMEOUT_S)
            count, rows = rows_of_link()
            check(count == 1 and rows == [(KEY, SPHERE_A, "")],
                  "the second row moved up into the first (%r)" % (rows,))
        yield from settled("first row removed", True, False)
        pixels("removed-first", ("A",), ("B",))

        if press("remove1"):
            ok = yield ("until", lambda: link.getParam("light1") is None, POLL_TIMEOUT_S)
            check(ok, "Remove on the last row leaves no rows within %g s" % POLL_TIMEOUT_S)
        stage = yield from stage_when("3 every row removed", "no light link", unauthored(LIGHT_LINK))
        check_unauthored("3", stage, (LIGHT_LINK,), "with every row removed, no light link is authored")
        pixels("removed-all", ("A", "B", "ground"), ())
        yield from show_render("usd_lightlink-3-rows.png")

    def state_shadow(delegates):
        section("4 shadow link")
        yield from set_rules([row(KEY, includes=SPHERE_B, type_=SHADOW_LINK)])
        expected = {SPHERE_B: True, SPHERE_A: False, GROUND: False}
        holds = membership_is(SHADOW_LINK, expected)
        stage = yield from stage_when("4", "the shadow link", lambda st: holds(st) and unauthored(LIGHT_LINK)(st))
        check_membership("4", stage, SHADOW_LINK, expected)
        check_unauthored("4", stage, (LIGHT_LINK,), "the light link stays unauthored")
        for label, delegate, ref, img in renders("shadow", delegates):
            context = "4 %s" % label
            if ref is None or img is None:
                check(False, "%s: both renders are readable" % context)
                continue
            lit_ground = luminance(ref, "ground")
            shadowed = [luminance(ref, n) for n in ("shadow A", "shadow B")]
            casts = lit_ground is not None and lit_ground >= MIN_LIT and all(s is not None and s <= SHADOW_SHARE * lit_ground for s in shadowed)
            check(casts, "%s: the reference has both shadows (ground %s, shadows %s)" % (context, lit_ground, shadowed))
            settle_patches(context, delegate, ref, img, ("A", "B", "ground"), (), ("shadow B",))
            if lit_ground is None or luminance(img, "shadow A") is None:
                check(False, "%s: the shadow A point can be read" % context)
                continue
            got = luminance(img, "shadow A")
            check(abs(got - lit_ground) <= tolerance(delegate, lit_ground),
                  "%s: A's shadow leaves the ground, which reads the reference's lit ground level (%.1f against %.1f)"
                  % (context, got, lit_ground))
        yield from show_render("usd_lightlink-4-shadow.png")

    def state_prim_centric(delegates):
        section("5 prim-centric")
        yield from set_rules([row(SPHERE_B, excludes=KEY, reversed_=True)])
        expected = {SPHERE_B: False, SPHERE_A: True, GROUND: True}
        stage = yield from stage_when("5", "the prim-centric rule", membership_is(LIGHT_LINK, expected))
        check_membership("5", stage, LIGHT_LINK, expected)
        for label, delegate, ref, img in renders("primcentric", delegates):
            context = "5 %s" % label
            if ref is None or img is None:
                check(False, "%s: both renders are readable" % context)
                continue
            settle_patches(context, delegate, ref, img, ("A", "ground"), ("B",))
        yield from show_render("usd_lightlink-5-prim-centric.png")

    def state_collection(delegates):
        section("6 collection row")
        yield from set_rules([row(KEY, includes="%pair")], [("/collections", "pair", SPHERE_B, "")])
        expected = {SPHERE_B: True, SPHERE_A: False, GROUND: False}

        def pair(st):
            holder = st.GetPrimAtPath("/collections")
            query = Usd.CollectionAPI(holder, "pair").ComputeMembershipQuery() if holder else None
            return None if query is None else (bool(query.IsPathIncluded(Sdf.Path(SPHERE_B))),
                                               bool(query.IsPathIncluded(Sdf.Path(SPHERE_A))))

        holds = membership_is(LIGHT_LINK, expected)
        stage = yield from stage_when("6", "the collection and its rule", lambda st: holds(st) and pair(st) == (True, False))
        check_membership("6", stage, LIGHT_LINK, expected)
        got = None if stage is None else pair(stage)
        check(got == (True, False), "6: /collections holds a collection \"pair\" of sphere B alone (got %r)" % (got,))
        for label, delegate, ref, img in renders("collection", delegates):
            context = "6 %s" % label
            if ref is None or img is None:
                check(False, "%s: both renders are readable" % context)
                continue
            settle_patches(context, delegate, ref, img, ("B",), ("A",))
        yield from show_render("usd_lightlink-6-collection.png")

    def state_warnings():
        section("7 warnings")
        yield from set_rules([row(KEY, includes=SPHERE_A), row(KEY, includes=SPHERE_A, type_=SHADOW_LINK)])
        read_stage()
        ok = yield from wait_message(lambda m: "ignore" in m)
        text = message_of(link)
        check(ok, "7: the node warns about renderers within %g s (%r)" % (POLL_TIMEOUT_S, text))
        lines = [l for l in text.split("\n") if "Renderers that ignore" in l]
        check(len(lines) == 1 and "Storm" in lines[0], "7: one line names Storm as ignoring the links (%r)" % (lines,))
        check(bool(lines) and not any(n in lines[0] for n in ("Cycles", "MoonRay", "Natron Utility")),
              "7: that line names no renderer that honours the links (%r)" % (lines,))
        check(bool(lines) and "light links and shadow links" in lines[0],
              "7: with both link types authored, the line covers both (%r)" % (lines,))
        check(link.getPersistentMessageType() == NatronEngine.Natron.MessageTypeEnum.eMessageTypeWarning,
              "7: the message is a warning")

        yield from set_rules([row("/World/NoSuchLight", includes=SPHERE_A)])
        read_stage()
        ok = yield from wait_message(lambda m: "no lights matched" in m)
        check(ok, "7: a Light pattern matching nothing says no lights matched (%r)" % message_of(link))

        yield from set_rules([row(KEY, includes="/World/NoSuchPrim")])
        read_stage()
        ok = yield from wait_message(lambda m: "/World/NoSuchPrim" in m and "matches no prim" in m)
        check(ok, "7: an Includes pattern matching nothing names the pattern (%r)" % message_of(link))

        app.selectNode(link, True)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_lightlink-7-warnings.png")

    def state_panel():
        section("8 panel at five rows")
        rows = [row(KEY, includes=SPHERE_A, excludes=GROUND, type_=(SHADOW_LINK if i % 2 else LIGHT_LINK))
                for i in range(PANEL_ROWS)]
        yield from set_rules(rows)
        gt.close_all_panels()
        view = node_graph_view()
        if not check(view is not None, "8: the node graph is on screen"):
            return
        # The slot opens a panel only for a node selected alone.
        app.clearSelection()
        app.selectNode(link, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(link) is not None, POLL_TIMEOUT_S)
        if not check(ok, "8: the panel opens within %g s" % POLL_TIMEOUT_S):
            return
        panel = panel_of(link)

        def labels():
            found = {}
            for w in panel.findChildren(QLabel):
                try:
                    text = w.text().strip()
                    m = LABEL_PATTERN.match(text)
                    if m and w.isVisibleTo(panel):
                        found.setdefault(m.group(1), []).append(hold(w))
                except RuntimeError:
                    continue
            return found

        def buttons(tip):
            # The knob tooltip is rich text led by the script name, so the hint is a substring.
            found = []
            for b in panel.findChildren(QAbstractButton):
                try:
                    if tip in b.toolTip() and b.isVisibleTo(panel):
                        found.append(hold(b))
                except RuntimeError:
                    continue
            return found

        ok = yield ("until", lambda: all(len(labels().get(s, [])) >= PANEL_ROWS for s in ROW_STEMS)
                    and len(buttons(ADD_AFTER_TIP)) >= PANEL_ROWS and len(buttons(REMOVE_TIP)) >= PANEL_ROWS,
                    POLL_TIMEOUT_S)
        found = labels()
        report("NOTE label counts %r, Add After buttons %d (%r), Remove buttons %d"
               % (dict((k, len(v)) for k, v in found.items()), len(buttons(ADD_AFTER_TIP)),
                  [b.text() for b in buttons(ADD_AFTER_TIP)][:2], len(buttons(REMOVE_TIP))))
        for stem in ROW_STEMS:
            check(len(found.get(stem, [])) >= PANEL_ROWS,
                  "8: the panel shows a %s label for each of %d rows (%d)" % (stem, PANEL_ROWS, len(found.get(stem, []))))
        add_buttons, remove_buttons = buttons(ADD_AFTER_TIP), buttons(REMOVE_TIP)
        check(len(add_buttons) >= PANEL_ROWS, "8: %d Add After buttons for %d rows" % (len(add_buttons), PANEL_ROWS))
        check(len(remove_buttons) >= PANEL_ROWS, "8: %d Remove buttons for %d rows" % (len(remove_buttons), PANEL_ROWS))

        for kind, stem, group in (("Add After", "addAfter", add_buttons), ("Remove", "remove", remove_buttons)):
            for i in range(1, PANEL_ROWS + 1):
                n = len([b for b in group if ("<b>%s%d</b>" % (stem, i)) in b.toolTip()])
                check(n == 1, "8: row %d has exactly one %s button (%d)" % (i, kind, n))

        targets = [w for stem in ROW_STEMS for w in found.get(stem, [])] + add_buttons + remove_buttons
        area = None
        ancestor = panel.parentWidget()
        while ancestor is not None and area is None:
            if isinstance(ancestor, QScrollArea):
                area = hold(ancestor)
            ancestor = ancestor.parentWidget()
        if check(area is not None, "8: the panel sits in a scroll area"):
            screen = QGuiApplication.primaryScreen().geometry()
            view_box = QRect(area.viewport().mapToGlobal(area.viewport().rect().topLeft()), area.viewport().size())
            check(screen.contains(view_box),
                  "8: the scroll area viewport lies on the %dx%d screen (%r)" % (screen.width(), screen.height(), view_box))
        bar = area.verticalScrollBar() if area is not None else None
        taller = area is not None and panel.height() > area.viewport().height()
        scrolls = bar is not None and bar.maximum() > 0
        fits = area is not None and not taller
        report("NOTE knob area %s, content height %s, viewport height %s, scroll range %s"
               % ("none" if area is None else "found", None if area is None else area.widget().height(),
                  None if area is None else area.viewport().height(), None if bar is None else bar.maximum()))
        check(fits or (taller and scrolls), "8: the panel fits the viewport or scrolls to its whole height")

        hidden = []
        clipped = []
        for w in targets:
            try:
                if area is not None and scrolls:
                    area.ensureWidgetVisible(w, 0, 0)
                    QApplication.processEvents()
                if not w.isVisibleTo(panel):
                    hidden.append(w.text() or w.toolTip()[:20])
                    continue
                if area is not None:
                    box = QRect(w.mapTo(area.viewport(), w.rect().topLeft()), w.size())
                    if not area.viewport().rect().contains(box):
                        clipped.append(w.text() or w.toolTip()[:20])
                text = w.text() if hasattr(w, "text") else ""
                if text and not getattr(w, "wordWrap", lambda: False)() and w.width() < w.fontMetrics().horizontalAdvance(text):
                    clipped.append(text)
            except RuntimeError:
                hidden.append("<gone>")
        check(not hidden, "8: every label and button is shown (hidden: %r)" % hidden)
        check(not clipped, "8: every label and button can be brought fully into view with its text whole (cut: %r)" % clipped)
        if bar is not None:
            bar.setValue(0)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_lightlink-8-panel.png")

    def steps():
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "a viewer is up")
        gt.close_all_panels()
        delegates = available_delegates()
        require(any(d == UTILITY_ID for _, d in delegates), "Natron Utility is available (%r)" % (delegates,))
        yield from guarded("state 1", state_scene(delegates))
        yield from guarded("state 2", state_include(delegates))
        yield from guarded("state 3", state_rows(delegates))
        yield from guarded("state 4", state_shadow(delegates))
        yield from guarded("state 5", state_prim_centric(delegates))
        yield from guarded("state 6", state_collection(delegates))
        yield from guarded("state 7", state_warnings())
        yield from guarded("state 8", state_panel())
        viewer.disconnectInput(0)

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "script error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
