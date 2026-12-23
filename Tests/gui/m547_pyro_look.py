"""A burning sphere baked, bound to a volume material and rendered: GeoPrimitive sphere -> VDBFromPolygons (fog) ->
PyroSolver -> PyroBakeVolume -> GeoToUSD (Scene input: USDVolumeMaterial) -> USDMerge with a USDCamera -> USDRender -> Write.

The solver is M543's fire (the sphere's fog is the flame and the temperature source), solved on the CPU. PyroBakeVolume
uses the Fire initialize preset with Assign Material on and Material Path set to the USDVolumeMaterial's prim, whose
Emission Color Field reads the baked colour emission volume at Emission Strength EMISSION_STRENGTH.

Sections:
  - bake output: the GeoToUSD flattened to a .usda holds a volume whose fields include density and emission, the volume
    prim carries material:binding to the USDVolumeMaterial, and with Max Vis Resolution off no purpose is authored;
  - storm: USDRender in Storm writes a PNG whose centre holds lit, red-dominant pixels over a dark background;
  - cycles: the same through Cycles (SKIP when the build lists no available Cycles delegate);
  - post-process: a VDBConvert at 16-bit VDB Precision between the bake and the GeoToUSD, still rendering fire;
  - max vis resolution: with it on the stage holds a render-purpose and a proxy-purpose volume, both bound to the material, and
    the Storm render matches the knob-off render, the render using the full-resolution volume.
Renders: m547_pyro_look_<name>.png in $NATRON_GUI_TEST_OUT. Rendering the first frame solves frames 1 to RENDER_FRAME on
the CPU, so the first section is the slow one.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m547_pyro_look.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

RENDER_FRAME = 8
RENDER_TIMEOUT_S = 600.0
STARTUP_TIMEOUT_S = 60.0
FORMAT_W = 480
FORMAT_H = 270
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
CAMERA_Z = 8.0
MAX_VIS_RESOLUTION = 8
# GeoPrimitive's Type, PyroSolver's Use Gpu, VDBConvert's Convert To and VDB Precision.
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
VDB_CONVERT_TO_VDB = 1
VDB_PRECISION_16 = 1
STORM_ID = "HdStormRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
# Pixels count as lit above LIT_SUM (sum of the 8-bit channels); the background corners must stay under DARK_SUM.
LIT_SUM = 60
DARK_SUM = 45
MIN_LIT_FRACTION = 0.002
MIN_RED_OVER_BLUE = 1.3
EMISSION_STRENGTH = 1.0
# Mean absolute difference between two renders, in 8-bit levels over the pixels lit in either.
MAX_RENDER_DIFFERENCE = 6.0

try:
    from pxr import Usd, UsdGeom, UsdShade
    from PySide6.QtGui import QImage

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def delegate_index(knob, delegate_id):
        for i in range(len(knob.getOptions())):
            if knob.getOption(i) == delegate_id:
                return i
        return None

    app.getProjectParam("frameRange").set(1, RENDER_FRAME)
    app.addFormat("m547Look %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m547Look" in o), len(format_options) - 1))

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SHAPE_SPHERE)
    param(sphere, "sphereRadius").setValue(SPHERE_RADIUS)
    fog = make("VDBFromPolygons", 0, 100)
    require(fog.connectInput(0, sphere), "connect the GeoPrimitive into the VDBFromPolygons")
    param(fog, "fogVDB").setValue(True)
    param(fog, "distanceVDB").setValue(False)
    param(fog, "fogName").setValue("flame")
    param(fog, "voxelSize").setValue(VOXEL_SIZE)
    solver = make("PyroSolver", 0, 200)
    require(solver.connectInput(0, fog), "connect the VDBFromPolygons into the PyroSolver")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "numberOfSources").setValue(2)
    param(solver, "source1SourceVolume").setValue("flame")
    param(solver, "source1TargetField").setValue("flame")
    param(solver, "source2SourceVolume").setValue("flame")
    param(solver, "source2TargetField").setValue("temperature")
    param(solver, "createFlameField").setValue(True)
    param(solver, "emitDensityFromFlame").setValue(True)
    param(solver, "addExpansion").setValue(True)
    param(solver, "useGpu").setValue(USE_GPU_OFF)

    material = make("USDVolumeMaterial", 300, 200)
    material_path = str(param(material, "primPath").getValue())
    require(bool(material_path), "the USDVolumeMaterial has a Prim Path")
    param(material, "emissionColorField").setValue("emission")
    param(material, "emissionStrength").setValue(EMISSION_STRENGTH)

    bake = make("PyroBakeVolume", 0, 300)
    require(bake.connectInput(0, solver), "connect the PyroSolver into the PyroBakeVolume")
    for enable in ("enableSmoke", "enableScatter", "enableFire"):
        param(bake, enable).setValue(True)
        require(bool(param(bake, enable).getValue()), "%s is on after setting it" % enable)
    param(bake, "bakeEmissionVolume").setValue(True)
    param(bake, "assignMaterial").setValue(True)
    param(bake, "materialPath").setValue(material_path)
    enable_max_vis = param(bake, "enableMaxVisResolution")
    param(bake, "maxVisResolution").setValue(MAX_VIS_RESOLUTION)

    post = make("VDBConvert", 300, 300)
    param(post, "convertTo").setValue(VDB_CONVERT_TO_VDB)
    param(post, "VDBPrecision").setValue(VDB_PRECISION_16)

    to_usd = make("GeoToUSD", 0, 400)
    require(to_usd.connectInput(0, bake), "connect the PyroBakeVolume into the GeoToUSD")
    require(to_usd.connectInput(1, material), "connect the USDVolumeMaterial into the GeoToUSD's Scene input")

    camera = make("USDCamera", 300, 400)
    param(camera, "translate").set(0.0, 0.0, CAMERA_Z)
    merge = make("USDMerge", 0, 500)
    require(merge.connectInput(0, to_usd), "connect the GeoToUSD into the USDMerge")
    require(merge.connectInput(1, camera), "connect the USDCamera into the USDMerge")
    render = make("USDRender", 0, 600)
    require(render.connectInput(0, merge), "connect the USDMerge into the USDRender")
    renderer = param(render, "renderer")

    writer_path = os.path.join(work_dir, "m547_render.png")
    write = app.createWriter(writer_path)
    require(write is not None, "create a Write")
    write.setPosition(0, 700)
    require(write.connectInput(0, render), "connect the Write to the USDRender")

    probe = make("USDWrite", 300, 500)
    counter = [0]

    def read_stage(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "look%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def volumes_of(stage):
        return [prim for prim in stage.Traverse() if prim.GetTypeName() == "Volume"]

    def field_names(stage):
        names = set()
        for prim in stage.Traverse():
            if prim.GetTypeName() == "OpenVDBAsset":
                value = prim.GetAttribute("fieldName").Get()
                if value:
                    names.add(str(value))
        return names

    def purpose_of(prim):
        value = UsdGeom.Imageable(prim).GetPurposeAttr().Get()
        return str(value) if value else ""

    def bound_material(prim):
        targets = UsdShade.MaterialBindingAPI(prim).GetDirectBindingRel().GetTargets()
        return str(targets[0]) if targets else ""

    def render_to(name, delegate_id):
        """Renders RENDER_FRAME through delegate_id to m547_pyro_look_<name>.png; returns the QImage or None."""
        index = delegate_index(renderer, delegate_id)
        if index is None:
            return None
        renderer.setValue(index)
        if os.path.exists(writer_path):
            os.remove(writer_path)
        write.getParam("filename").setValue(writer_path)
        app.renderBlocking(write, RENDER_FRAME, RENDER_FRAME)
        if not os.path.isfile(writer_path):
            return None
        image = QImage(writer_path)
        if image.isNull():
            return None
        kept = os.path.join(OUT, "m547_pyro_look_%s.png" % name)
        image.save(kept)
        report("SHOT " + kept)
        return image.convertToFormat(QImage.Format_RGB32)

    def centre_pixels(image):
        w, h = image.width(), image.height()
        out = []
        for y in range(h // 4, 3 * h // 4):
            for x in range(w // 4, 3 * w // 4):
                c = image.pixel(x, y)
                out.append(((c >> 16) & 255, (c >> 8) & 255, c & 255))
        return out

    def corner_sums(image):
        w, h = image.width(), image.height()
        sums = []
        for x, y in ((2, 2), (w - 3, 2), (2, h - 3), (w - 3, h - 3)):
            c = image.pixel(x, y)
            sums.append(((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255))
        return sums

    def check_fire(label, image):
        if not check(image is not None, "%s rendered a readable image" % label):
            return
        pixels = centre_pixels(image)
        lit = [p for p in pixels if sum(p) > LIT_SUM]
        fraction = len(lit) / float(len(pixels))
        check(fraction > MIN_LIT_FRACTION, "%s: the centre holds lit pixels (%.4f of them, wanted > %.4f)" % (label, fraction, MIN_LIT_FRACTION))
        if not lit:
            return
        red = sum(p[0] for p in lit) / float(len(lit))
        green = sum(p[1] for p in lit) / float(len(lit))
        blue = sum(p[2] for p in lit) / float(len(lit))
        report("NOTE %s: lit centre mean RGB %.1f %.1f %.1f" % (label, red, green, blue))
        check(red >= green and red > blue * MIN_RED_OVER_BLUE, "%s: the lit centre is red-dominant (R %.1f, G %.1f, B %.1f)" % (label, red, green, blue))
        corners = corner_sums(image)
        check(max(corners) < DARK_SUM, "%s: the background corners are dark (channel sums %r)" % (label, corners))

    def mean_difference(a, b):
        if a.size() != b.size():
            return None
        total = 0.0
        counted = 0
        for y in range(a.height()):
            for x in range(a.width()):
                ca, cb = a.pixel(x, y), b.pixel(x, y)
                pa = ((ca >> 16) & 255, (ca >> 8) & 255, ca & 255)
                pb = ((cb >> 16) & 255, (cb >> 8) & 255, cb & 255)
                if sum(pa) > LIT_SUM or sum(pb) > LIT_SUM:
                    total += sum(abs(pa[i] - pb[i]) for i in range(3)) / 3.0
                    counted += 1
        return total / counted if counted else 0.0

    def steps():
        section("bake output")
        stage = read_stage(RENDER_FRAME)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % RENDER_FRAME)
        volumes = volumes_of(stage)
        check(len(volumes) == 1, "the stage holds one volume with Max Vis Resolution off (%d)" % len(volumes))
        names = field_names(stage)
        report("NOTE bake fields: %r" % sorted(names))
        check("density" in names, "the bake outputs a density field")
        check("emission" in names, "the bake outputs an emission field")
        if volumes:
            check(bound_material(volumes[0]) == material_path,
                  "the volume carries material:binding to %s (%r)" % (material_path, bound_material(volumes[0])))
            check(purpose_of(volumes[0]) in ("", "default"), "with Max Vis Resolution off the volume has no authored purpose (%r)" % purpose_of(volumes[0]))
        check(stage.GetPrimAtPath(material_path).IsValid(), "the stage holds the material prim %s" % material_path)
        yield ("sleep", 100)

        section("storm")
        storm = render_to("storm", STORM_ID)
        check(storm is not None, "USDRender renders through Storm to a PNG")
        check_fire("storm", storm)
        storm_off = storm

        section("cycles")
        cycles = render_to("cycles", CYCLES_ID)
        if delegate_index(renderer, CYCLES_ID) is None:
            report("SKIP cycles: the USDRender Renderer lists no Cycles delegate")
        else:
            check(cycles is not None, "USDRender renders through Cycles to a PNG")
            check_fire("cycles", cycles)

        section("post-process")
        require(post.connectInput(0, bake), "connect the PyroBakeVolume into the VDBConvert")
        to_usd.disconnectInput(0)
        require(to_usd.connectInput(0, post), "connect the VDBConvert into the GeoToUSD")
        post_image = render_to("post_process", STORM_ID)
        check(post_image is not None, "USDRender renders through Storm with 16-bit volumes")
        check_fire("post process", post_image)
        to_usd.disconnectInput(0)
        require(to_usd.connectInput(0, bake), "connect the PyroBakeVolume back into the GeoToUSD")

        section("max vis resolution")
        enable_max_vis.setValue(True)
        stage = read_stage(RENDER_FRAME)
        require(stage is not None, "the GeoToUSD flattens with Max Vis Resolution on")
        volumes = volumes_of(stage)
        purposes = sorted(purpose_of(v) for v in volumes)
        check(purposes == ["proxy", "render"], "the stage holds a render-purpose and a proxy-purpose volume (%r)" % (purposes,))
        for volume in volumes:
            check(bound_material(volume) == material_path, "the %s volume carries material:binding (%r)" % (purpose_of(volume), bound_material(volume)))
        max_vis_image = render_to("max_vis", STORM_ID)
        check(max_vis_image is not None, "USDRender renders through Storm with Max Vis Resolution on")
        check_fire("max vis", max_vis_image)
        if max_vis_image is not None and storm_off is not None:
            difference = mean_difference(storm_off, max_vis_image)
            check(difference is not None and difference <= MAX_RENDER_DIFFERENCE,
                  "the render matches the knob-off render, using the full-resolution volume (mean difference %r, wanted <= %.1f)"
                  % (difference, MAX_RENDER_DIFFERENCE))
        yield ("sleep", 100)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
