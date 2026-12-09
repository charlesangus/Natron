"""M586 - USD Component Builder: a component published from a graph of the four component nodes, its
thumbnail rewritten from the Write Thumbnail button, and the published component loaded with
USDReference and USDVariant.

Publish graph: GeoPrimitive (cube) -> GeoToUSD -> USDComponentGeometry "box" and GeoPrimitive
(sphere) -> GeoToUSD -> USDComponentGeometry "sphere" -> USDComponentGeometryVariants, which two
USDAssignMaterial nodes (a red and a blue USDPreviewSurface) bind to the mesh; the looks go through
two USDComponentMaterial nodes ("red", then "blue") into USDComponentOutput, which writes
<out>/chair/chair.usd with an automatic thumbnail on the Natron Utility renderer.
Load graph: USDRead(set) -> USDReference(chair.usd) -> USDVariant(geo) -> USDVariant(mtl) -> USDWrite,
once per geometry and material combination.

Checks:
 1. Every knob of the four component nodes exists, has the readable form of its script name as its
    label, and reads back what was set; the Thumbnail page's knobs follow Thumbnail Mode.
 2. The variant menus of USDComponentGeometryVariants and USDComponentOutput list the variants upstream.
 3. Rendering the Output writes <name>.usd, payload.usdc, geo.usdc, mtl.usdc and thumbnail.png; the top
    file has kind component, asset info, the class inherit, a payload, and both variant sets.
 4. Write Thumbnail rewrites thumbnail.png while the event loop keeps turning, and a knob changed while
    it runs cancels it, leaving the file as it was.
 5. Each geometry and material combination loads with the selected variants, the geometry's own point
    count, and the material's colour bound to its mesh.

Run through Tests/gui/run-gui-test.sh. results.txt goes to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

try:
    from pxr import Sdf, Usd, UsdGeom, UsdShade
    from PySide6.QtCore import QTimer

    from guitest import OUT, check, finish, plugin_problem, require, run, section

    out_dir = os.path.join(OUT, "work", "m586-%d" % int(time.time() * 1000))
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    folder = os.path.join(out_dir, "assets", "chair")
    top_path = os.path.join(folder, "chair.usd")
    thumbnail_path = os.path.join(folder, "thumbnail.png")
    set_path = os.path.join(out_dir, "set.usda")
    INSTANCE = "/set/chair_01"
    UTILITY_RENDERER = "HdNatronUtilityRendererPlugin"
    with open(set_path, "w") as set_file:
        set_file.write('#usda 1.0\ndef Xform "set"\n{\n}\n')

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def choice_index(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                return i
        return -1

    def choice_ids(p):
        return [p.getOption(i) for i in range(p.getNumOptions())]

    def set_choice(p, entry_id):
        i = choice_index(p, entry_id)
        require(i >= 0, "%s offers %s" % (p.getScriptName(), entry_id))
        p.setValue(i)

    def choice_id(p):
        return p.getOption(p.getValue())

    def connect(node, input_node, index=0):
        require(node.connectInput(index, input_node),
                "connect %s to input %d of %s" % (input_node.getScriptName(), index, node.getScriptName()))

    def message(node):
        return node.getPersistentMessage() or ""

    def close(a, b):
        return abs(a - b) < 1e-6

    # ColorParam.set takes four values even for an RGB param; an alpha the param holds is left as it is.
    def set_rgb(p, rgb):
        alpha = 1.0
        if p.getNumDimensions() > 3:
            try:
                alpha = p.getValue(3)
            except Exception:
                alpha = 1.0
        p.set(rgb[0], rgb[1], rgb[2], alpha)

    def read(p, kind):
        if kind == "choice":
            return choice_id(p)
        if kind == "int2":
            v = p.get()
            return (v.x, v.y)
        if kind == "colour":
            v = p.get()
            return (v.r, v.g, v.b)
        return p.getValue()

    def write(p, kind, value):
        if kind == "choice":
            set_choice(p, value)
        elif kind == "int2":
            p.set(value[0], value[1])
        elif kind == "colour":
            set_rgb(p, value)
        else:
            p.setValue(value)

    def same(kind, a, b):
        if kind == "double":
            return close(a, b)
        if kind == "colour":
            return all(close(x, y) for x, y in zip(a, b))
        return a == b

    def check_knobs(node, specs):
        """specs: (name, label, kind, default, test value, value to leave). A None default or test
        value skips that check; a None value to leave keeps the test value."""
        who = node.getScriptName()
        for name, label, kind, default, test, final in specs:
            p = param(node, name)
            check(p.getLabel() == label, "%s %s is labelled %r (%r)" % (who, name, label, p.getLabel()))
            if kind in ("button", "label"):
                continue
            if default is not None:
                actual = read(p, kind)
                check(same(kind, actual, default), "%s %s defaults to %r (%r)" % (who, label, default, actual))
            if test is not None:
                write(p, kind, test)
                actual = read(p, kind)
                check(same(kind, actual, test), "%s %s reads back %r (%r)" % (who, label, test, actual))
            if final is not None:
                write(p, kind, final)

    def render(writer, path):
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(writer, 1, 1)
        require(os.path.isfile(path), "the write produces " + os.path.basename(path), message(writer))

    def mesh_under(stage, root):
        prim = stage.GetPrimAtPath(root)
        if prim:
            for descendant in Usd.PrimRange(prim):
                if descendant.IsA(UsdGeom.Mesh):
                    return descendant
        return None

    def red_channel(material):
        for prim in Usd.PrimRange(material.GetPrim()):
            shader = UsdShade.Shader(prim)
            if shader and shader.GetShaderId() == "UsdPreviewSurface":
                colour = shader.GetInput("diffuseColor").Get()
                return colour[0]
        return None

    def thumbnail_stamp():
        if not os.path.isfile(thumbnail_path):
            return None
        info = os.stat(thumbnail_path)
        return (info.st_mtime_ns, info.st_size)

    # Every node is held in a variable for the whole run, since PySide child wrappers die with
    # temporary parents.
    def geometry_variant(primitive, name, y):
        source = make("GeoPrimitive", y, 0)
        set_choice(param(source, "type"), primitive)
        to_usd = make("GeoToUSD", y, 100)
        # The default prefix is the node name, which would give each variant a different prim.
        param(to_usd, "pathPrefix").setValue("/geo")
        connect(to_usd, source)
        component = make("USDComponentGeometry", y, 200)
        connect(component, to_usd, 0)
        param(component, "variantName").setValue(name)
        return [source, to_usd, component]

    box_chain = geometry_variant("cube", "box", 0)
    sphere_chain = geometry_variant("sphere", "sphere", 300)
    box, sphere = box_chain[-1], sphere_chain[-1]
    variants = make("USDComponentGeometryVariants", 150, 300)
    connect(variants, box, 0)
    connect(variants, sphere, 1)

    def look(name, colour, y):
        surface = make("USDPreviewSurface", 600, y)
        param(surface, "primPath").setValue("/" + name)
        set_rgb(param(surface, "diffuseColor"), colour)
        assign = make("USDAssignMaterial", 600, y + 100)
        connect(assign, variants, 0)
        connect(assign, surface, 1)
        param(assign, "primPattern").setValue("/ASSET/geo")
        return surface, assign

    red_surface, red_assign = look("Red", (0.8, 0.1, 0.1), 0)
    blue_surface, blue_assign = look("Blue", (0.1, 0.2, 0.8), 300)
    red = make("USDComponentMaterial", 150, 400)
    connect(red, variants, 0)
    connect(red, red_assign, 1)
    param(red, "variantName").setValue("red")
    blue = make("USDComponentMaterial", 150, 500)
    connect(blue, red, 0)
    connect(blue, blue_assign, 1)
    param(blue, "variantName").setValue("blue")
    output = make("USDComponentOutput", 150, 600)
    connect(output, blue, 0)

    thumbnail_ticks = []

    def steps():
        # 1. Knobs and labels.
        section("knobs")
        check_knobs(box, [
            ("variantName", "Variant Name", "string", None, "cube", "box"),
            ("enforceKindHierarchy", "Enforce Kind Hierarchy", "bool", True, False, True),
        ])
        check_knobs(sphere, [("variantName", "Variant Name", "string", None, None, None)])
        check_knobs(variants, [
            ("variantSet", "Variant Set", "string", "geo", "shape", "geo"),
            ("prefix", "Prefix", "string", "", "p_", ""),
            ("workingVariant", "Working Variant", "choice", None, None, None),
        ])
        check_knobs(red, [
            ("file", "File", "string", None, None, None),
            ("reload", "Reload", "button", None, None, None),
            ("sourceRoot", "Source Root", "string", None, "/Look", ""),
            ("targetPattern", "Target Pattern", "string", "", "/ASSET/geo//box", ""),
            ("matchBy", "Match By", "choice", "path", "name", "path"),
            ("variantSet", "Variant Set", "string", "mtl", "look", "mtl"),
            ("variantName", "Variant Name", "string", None, "crimson", "red"),
        ])
        check_knobs(output, [
            ("rootPrim", "Root Prim", "string", None, "thing", "chair"),
            ("classInherits", "Class Inherits", "bool", True, False, True),
            ("instanceable", "Instanceable", "bool", False, True, False),
            ("setDefaultVariants", "Set Default Variants", "bool", True, False, True),
            ("defaultGeometryVariant", "Default Geometry Variant", "label", None, None, None),
            ("defaultMaterialVariant", "Default Material Variant", "label", None, None, None),
            ("assetName", "Asset Name", "string", "", "chair_asset", ""),
            ("assetVersion", "Asset Version", "string", "", None, "v002"),
            ("location", "Location", "string", None, None, top_path),
            ("payloadLayer", "Payload Layer", "string", "payload.usdc", "p.usd", "payload.usdc"),
            ("geometryLayer", "Geometry Layer", "string", "geo.usdc", "g.usd", "geo.usdc"),
            ("materialLayer", "Material Layer", "string", "mtl.usdc", "m.usd", "mtl.usdc"),
            ("extraLayer", "Extra Layer", "string", "extra.usdc", "e.usd", "extra.usdc"),
            ("pathMode", "Path Mode", "choice", "relative", "absolute", "relative"),
            ("frameRange", "Frame Range", "choice", "project", "manual", "project"),
            ("firstFrame", "First Frame", "label", None, None, None),
            ("lastFrame", "Last Frame", "label", None, None, None),
            ("exportLiveTextures", "Export Live Textures", "bool", True, False, True),
            ("variantLayers", "Variant Layers", "bool", False, True, False),
            ("variantLayersSet", "Variant Layers Set", "string", "geo", "shape", "geo"),
            ("variantLayersDirectory", "Variant Layers Directory", "string", "variants", "v", "variants"),
            ("recordDependencies", "Record Dependencies", "bool", True, False, True),
            ("thumbnailMode", "Thumbnail Mode", "choice", "automatic", "file", "automatic"),
            ("thumbnailFile", "Thumbnail File", "string", None, None, None),
            ("thumbnailFrame", "Thumbnail Frame", "label", None, None, None),
            ("thumbnailYaw", "Thumbnail Yaw", "double", 35.0, 50.0, 35.0),
            ("thumbnailPitch", "Thumbnail Pitch", "double", 20.0, 30.0, 20.0),
            ("thumbnailPadding", "Thumbnail Padding", "double", 0.1, 0.2, 0.1),
            ("thumbnailRenderer", "Thumbnail Renderer", "choice", UTILITY_RENDERER, None, None),
            ("thumbnailResolution", "Thumbnail Resolution", "int2", (512, 512), (96, 80), (64, 64)),
            ("thumbnailCamera", "Thumbnail Camera", "string", "", "/cam", ""),
            ("thumbnailDefaultLights", "Thumbnail Default Lights", "bool", True, False, True),
            ("thumbnailBackground", "Thumbnail Background", "choice", "transparent", "colour", "transparent"),
            ("thumbnailBackgroundColor", "Thumbnail Background Color", "colour", (0.18, 0.18, 0.18), (0.5, 0.25, 0.1), (0.18, 0.18, 0.18)),
            ("writeThumbnail", "Write Thumbnail", "button", None, None, None),
        ])

        yaw = param(output, "thumbnailYaw")
        mode = param(output, "thumbnailMode")
        if hasattr(yaw, "getIsEnabled"):
            check(yaw.getIsEnabled(), "Thumbnail Yaw is enabled in Automatic mode")
            set_choice(mode, "input")
            check(not yaw.getIsEnabled(), "Thumbnail Yaw is disabled in Input mode")
            set_choice(mode, "automatic")
            check(yaw.getIsEnabled(), "Thumbnail Yaw is enabled again in Automatic mode")

        # 2. The variant menus.
        section("variant menus")
        working = param(variants, "workingVariant")
        default_geo = param(output, "defaultGeometryVariant")
        default_mtl = param(output, "defaultMaterialVariant")
        ok = yield ("until", lambda: set(choice_ids(working)) >= set(["box", "sphere"]), 30.0)
        check(ok, "Working Variant lists the geometry variants (%r)" % (choice_ids(working),))
        ok = yield ("until", lambda: set(choice_ids(default_geo)) >= set(["box", "sphere"]), 30.0)
        check(ok, "Default Geometry Variant lists the geometry variants (%r)" % (choice_ids(default_geo),))
        ok = yield ("until", lambda: set(choice_ids(default_mtl)) >= set(["red", "blue"]), 30.0)
        check(ok, "Default Material Variant lists the material variants (%r)" % (choice_ids(default_mtl),))

        # 3. Publish.
        section("publish")
        render(output, top_path)
        problem = message(output)
        check("No thumbnail was written" not in problem, "publishing writes a thumbnail without a warning (%r)" % (problem,))
        for name in ("chair.usd", "payload.usdc", "geo.usdc", "mtl.usdc", "thumbnail.png"):
            path = os.path.join(folder, name)
            check(os.path.isfile(path) and os.path.getsize(path) > 0, "the folder holds a non-empty " + name)

        top = Sdf.Layer.FindOrOpen(top_path)
        require(top is not None, "the top file opens as a layer")
        spec = top.GetPrimAtPath("/chair")
        require(spec is not None, "the top file defines /chair")
        inherits = [str(p) for p in spec.inheritPathList.prependedItems]
        check(inherits == ["/__class__/chair"], "/chair inherits /__class__/chair (%r)" % (inherits,))
        check(len(spec.payloadList.prependedItems) == 1, "/chair has one payload")
        published = Usd.Stage.Open(top_path)
        prim = published.GetPrimAtPath("/chair")
        model = Usd.ModelAPI(prim)
        check(model.GetKind() == "component", "/chair has kind component (%r)" % (model.GetKind(),))
        check(model.GetAssetName() == "chair", "assetInfo name is chair (%r)" % (model.GetAssetName(),))
        check(model.GetAssetVersion() == "v002", "assetInfo version is v002 (%r)" % (model.GetAssetVersion(),))
        identifier = model.GetAssetIdentifier()
        check(identifier is not None and identifier.path == "./chair.usd",
              "assetInfo identifier is ./chair.usd (%r)" % (identifier,))
        sets = prim.GetVariantSets()
        check(sorted(sets.GetVariantSet("geo").GetVariantNames()) == ["box", "sphere"],
              "the geo variant set holds box and sphere (%r)" % (sets.GetVariantSet("geo").GetVariantNames(),))
        check(sorted(sets.GetVariantSet("mtl").GetVariantNames()) == ["blue", "red"],
              "the mtl variant set holds red and blue (%r)" % (sets.GetVariantSet("mtl").GetVariantNames(),))

        # 4. Write Thumbnail: responsive, then cancelled.
        section("write thumbnail")
        ticks = {"count": 0, "last": time.time(), "max_gap": 0.0}

        def tick():
            now = time.time()
            ticks["max_gap"] = max(ticks["max_gap"], now - ticks["last"])
            ticks["last"] = now
            ticks["count"] += 1

        timer = QTimer()
        timer.setInterval(20)
        timer.timeout.connect(tick)
        thumbnail_ticks.append(timer)
        param(output, "thumbnailResolution").set(256, 256)
        os.remove(thumbnail_path)
        timer.start()
        ticks["last"] = time.time()
        started = time.time()
        param(output, "writeThumbnail").trigger()
        ok = yield ("until", lambda: thumbnail_stamp() is not None, 180.0)
        elapsed = time.time() - started
        timer.stop()
        check(ok, "Write Thumbnail writes thumbnail.png (%r)" % (message(output),))
        check(ticks["count"] > 0, "the event loop kept turning while the thumbnail was written (%d ticks in %.1fs)" % (ticks["count"], elapsed))
        check(ticks["max_gap"] < 2.0, "no stall of the event loop reached 2 s (longest %.2fs)" % (ticks["max_gap"],))
        yield ("sleep", 500)

        before = thumbnail_stamp()
        param(output, "thumbnailResolution").set(2048, 2048)
        param(output, "writeThumbnail").trigger()
        param(output, "thumbnailYaw").setValue(70.0)
        yield ("sleep", 6000)
        check(thumbnail_stamp() == before, "a knob changed while Write Thumbnail runs cancels it: thumbnail.png is as it was")
        param(output, "thumbnailYaw").setValue(35.0)

        param(output, "thumbnailResolution").set(64, 64)
        param(output, "writeThumbnail").trigger()
        ok = yield ("until", lambda: thumbnail_stamp() != before, 120.0)
        check(ok, "pressing Write Thumbnail again, with no change, writes it (%r)" % (message(output),))

        # 5. Load the component.
        section("load")
        base = make("USDRead", 900, 0)
        param(base, "filename").setValue(set_path)
        reference = make("USDReference", 900, 100)
        set_choice(param(reference, "source"), "file")
        param(reference, "primPath").setValue(INSTANCE)
        param(reference, "file").setValue(top_path)
        connect(reference, base, 0)
        geo_select = make("USDVariant", 900, 200)
        param(geo_select, "primPattern").setValue(INSTANCE)
        param(geo_select, "variantSet").setValue("geo")
        connect(geo_select, reference, 0)
        mtl_select = make("USDVariant", 900, 300)
        param(mtl_select, "primPattern").setValue(INSTANCE)
        param(mtl_select, "variantSet").setValue("mtl")
        connect(mtl_select, geo_select, 0)
        writer = make("USDWrite", 900, 400)
        set_choice(param(writer, "exportMode"), "layered")
        connect(writer, mtl_select, 0)

        check(param(reference, "mode").getLabel() == "Mode" and param(reference, "sourcePrim").getLabel() == "Source Prim",
              "USDReference labels are the readable script names")
        check(param(geo_select, "variants").getLabel() == "Variants", "USDVariant Variants is labelled Variants")

        points = {}
        redness = {}
        for geometry in ("box", "sphere"):
            for material in ("red", "blue"):
                param(geo_select, "variant").setValue(geometry)
                param(mtl_select, "variant").setValue(material)
                name = "%s_%s" % (geometry, material)
                path = os.path.join(out_dir, "shots", name + ".usda")
                if not os.path.isdir(os.path.dirname(path)):
                    os.makedirs(os.path.dirname(path))
                param(writer, "filename").setValue(path)
                render(writer, path)
                stage = Usd.Stage.Open(path)
                instance = stage.GetPrimAtPath(INSTANCE)
                require(bool(instance), name + ": the shot has " + INSTANCE)
                check(instance.IsLoaded(), name + ": the payload is loaded")
                check(instance.GetVariantSets().GetVariantSet("geo").GetVariantSelection() == geometry,
                      name + ": geo selects " + geometry)
                check(instance.GetVariantSets().GetVariantSet("mtl").GetVariantSelection() == material,
                      name + ": mtl selects " + material)
                mesh = mesh_under(stage, INSTANCE)
                require(mesh is not None, name + ": a mesh is composed under " + INSTANCE)
                count = len(UsdGeom.Mesh(mesh).GetPointsAttr().Get() or [])
                check(count > 0, name + ": the mesh has points (%d)" % count)
                if geometry in points:
                    check(points[geometry] == count, name + ": the %s keeps its point count (%d vs %d)" % (geometry, count, points[geometry]))
                points[geometry] = count
                bound = UsdShade.MaterialBindingAPI(mesh).ComputeBoundMaterial()[0]
                check(bool(bound) and str(bound.GetPath()).startswith(INSTANCE + "/"),
                      name + ": the mesh binds a material under the instance (%r)" % (str(bound.GetPath()) if bound else None,))
                if bound:
                    redness[(geometry, material)] = red_channel(bound)
        check(points.get("box") != points.get("sphere"), "box and sphere differ in point count (%r)" % (points,))
        for geometry in ("box", "sphere"):
            red_value = redness.get((geometry, "red"))
            blue_value = redness.get((geometry, "blue"))
            check(red_value is not None and blue_value is not None and red_value > blue_value,
                  "%s: the red variant's diffuse colour is redder than the blue one's (%r vs %r)" % (geometry, red_value, blue_value))
        yield ("sleep", 100)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
