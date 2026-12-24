"""USDRetimeInstances with Random Values on a row of instances sharing one animated prototype, rendered
in Storm and in Cycles.

Graph: USDRead of a generated stage (a long-lens camera, a dome light, and a point instancer of six
instances of one thin blade with a yellow UsdPreviewSurface, whose scale and rotation are animated over
a 24 frame loop) into
USDRetimeInstances (Retime Using Random Values, 24 frame offsets from 0 to 23, time scale fixed at 1)
into USDRenderSettings (renderer under test, 960x360) into USDRender, with a Write on the USDRender.
Where the instances' blades sit in the picture is known from the camera, so each instance has a
column of the image to itself, wide enough that a blade leaning its furthest stays inside it.

Checks:
  - a probe USDWrite flattening the retimed scene at frame 1 shows the instancer with more than one
    prototype, a RetimedPrototypes group of copies, and protoIndices that use at least 3 distinct
    prototypes (this localises a failure that the pixel checks only report as "all in step");
  - per renderer (one missing from the Default Renderer menu fails, as does one that writes no image),
    on the rendered pixels, a blade being the pixels that differ from the border colour:
      without the node (the USDRenderSettings fed by the USDRead) at frame 13: every column holds a
        blade and no two columns differ by more than SAME_TOLERANCE pixels, since every instance is in
        step;
    two columns differ at a blade pixel of one that has no blade pixel of the other within
    EDGE_SLACK pixels, so antialiased edges falling a fraction of a pixel apart do not count;
      with the node at frames 1 and 13: every column holds a blade, at least half of the pairs of
        columns differ by DIFFER_MIN pixels or more, and the most different pair by MIN_SPREAD or more,
        since the instances are in different phases.
    The frame 13 renders with the node are the screenshots, m791_retime_instances_<renderer>_f13.png.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
RENDER_SIZE = (960, 360)
RENDERERS = [
    ("storm", "HdStormRendererPlugin"),
    ("cycles", "HdCyclesPlugin"),
]
FRAMES = (1, 13)
BASE_FRAME = 13

INSTANCES = 6
SPACING = 3.2
PIXELS_PER_UNIT = 40.0
COLUMN_HALF_WIDTH = int(SPACING * PIXELS_PER_UNIT / 2)
LOOP_FRAMES = 24
FIRST_SAMPLE = -LOOP_FRAMES
LAST_SAMPLE = 2 * LOOP_FRAMES

BACKGROUND_TOLERANCE = 48
MIN_BLADE_PIXELS = 150
EDGE_SLACK = 1
SAME_TOLERANCE = 24
DIFFER_MIN = 48
MIN_SPREAD = 150
MIN_DIFFERING_PAIRS = 0.5
MIN_DISTINCT_PROTOTYPES = 3
SEED = 3

INSTANCER = "/World/Inst"


def make_stage():
    """The scene: the blade rocks by up to 30 degrees while its height breathes, both on the same 24
    frame loop. A plain sine would give two phases the same pose; with the height out of step with the
    rocking, every phase of the loop is a pose of its own.

    The blade's colour comes from a material rather than displayColor, because Cycles' Hydra delegate
    gives a constant displayColor to the first instance of a prototype only. The blade is thin in depth
    so that the long lens shows no side faces on the off-centre instances, which would make columns
    that are in step differ."""
    rotations = []
    scales = []
    for t in range(FIRST_SAMPLE, LAST_SAMPLE + 1):
        phase = 2.0 * math.pi * t / LOOP_FRAMES
        rotations.append("%d: %.4f" % (t, 30.0 * math.sin(phase)))
        scales.append("%d: (0.15, %.4f, 0.02)" % (t, 1.0 + 0.25 * math.cos(phase)))
    positions = ", ".join("(%.3f, 0, 0)" % ((i - (INSTANCES - 1) / 2.0) * SPACING) for i in range(INSTANCES))
    indices = ", ".join("0" for _ in range(INSTANCES))
    return """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = %(last)d
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 150
        float horizontalAperture = 36
        float verticalAperture = 13.5
        float2 clippingRange = (1, 300)
        double3 xformOp:translate = (0, 1.25, 100)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DomeLight "Fill"
    {
        float inputs:intensity = 1
    }

    def Scope "Looks"
    {
        def Material "Yellow"
        {
            token outputs:surface.connect = </World/Looks/Yellow/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.9, 0.8, 0.1)
                float inputs:roughness = 0.6
                token outputs:surface
            }
        }
    }

    def PointInstancer "Inst"
    {
        rel prototypes = [</World/Inst/Prototypes/Blade>]
        int[] protoIndices = [%(indices)s]
        point3f[] positions = [%(positions)s]

        def Scope "Prototypes"
        {
            def Xform "Blade"
            {
                float xformOp:rotateZ.timeSamples = {
                    %(rotations)s
                }
                float3 xformOp:scale.timeSamples = {
                    %(scales)s
                }
                uniform token[] xformOpOrder = ["xformOp:rotateZ", "xformOp:scale"]

                def Cube "Geo" (
                    prepend apiSchemas = ["MaterialBindingAPI"]
                )
                {
                    rel material:binding = </World/Looks/Yellow>
                    double3 xformOp:translate = (0, 1, 0)
                    uniform token[] xformOpOrder = ["xformOp:translate"]
                }
            }
        }
    }
}
""" % {"last": LOOP_FRAMES, "indices": indices, "positions": positions,
       "rotations": ",\n                    ".join(rotations), "scales": ",\n                    ".join(scales)}


try:
    from PySide6.QtGui import QImage
    from pxr import Usd, UsdGeom

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    stage_path = os.path.join(work_dir, "m791_retime_instances_stage.usda")
    with open(stage_path, "w") as f:
        f.write(make_stage())

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    retime = make("USDRetimeInstances", 0, 100)
    settings = make("USDRenderSettings", 0, 200)
    render = make("USDRender", 0, 300)
    probe = make("USDWrite", 300, 100)
    read.getParam("filename").setValue(stage_path)

    knobs = {}
    for name in ("type", "instances", "retimeUsing", "frameOffsetMin", "frameOffsetMax", "frameOffsetVariations",
                 "frameOffsetSeed", "timeScaleMin", "timeScaleMax", "timeScaleVariations"):
        knobs[name] = retime.getParam(name)
        require(knobs[name] is not None, "USDRetimeInstances has a %s parameter" % name)
    options = [str(o) for o in knobs["retimeUsing"].getOptions()]
    require("randomValues" in options or "Random Values" in options,
            "Retime Using lists Random Values (%r)" % (options,))
    knobs["retimeUsing"].setValue(options.index("randomValues") if "randomValues" in options else options.index("Random Values"))
    knobs["instances"].setValue(INSTANCER)
    knobs["frameOffsetMin"].setValue(0.0)
    knobs["frameOffsetMax"].setValue(float(LOOP_FRAMES - 1))
    knobs["frameOffsetVariations"].setValue(LOOP_FRAMES)
    knobs["frameOffsetSeed"].setValue(SEED)
    knobs["timeScaleMin"].setValue(1.0)
    knobs["timeScaleMax"].setValue(1.0)
    knobs["timeScaleVariations"].setValue(1)

    require(retime.connectInput(0, read), "connect the USDRetimeInstances to the USDRead")
    require(settings.connectInput(0, retime), "connect the USDRenderSettings to the USDRetimeInstances")
    require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
    probe.getParam("exportMode").setValue(2)  # flattened

    def choice_options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, wanted):
        ids = choice_options(param)
        lowered = [i.lower() for i in ids]
        if wanted.lower() in lowered:
            param.set(lowered.index(wanted.lower()))
            return True
        return False

    def param_named(node, *names):
        wanted = [n.lower() for n in names]
        for p in node.getParams():
            if str(p.getScriptName()).lower() in wanted:
                return p
        return None

    def set_size(size):
        app.addFormat("m791retime %dx%d" % size)
        wanted = "%dx%d" % size
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "m791retime" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = settings.getParam("NatronParamFormatSize")
        require(dims is not None, "the settings node has a format Size parameter")
        dims.set(size[0], size[1])

    writer_state = {}

    def render_frame(name, frame):
        path = os.path.join(OUT, "%s.png" % name)
        if os.path.exists(path):
            os.remove(path)
        if "writer" not in writer_state:
            writer_state["writer"] = app.createWriter(path)
            require(writer_state["writer"] is not None, "create a Write")
            writer_state["writer"].setPosition(300, 300)
            require(writer_state["writer"].connectInput(0, render), "connect the Write to the USDRender")
        writer = writer_state["writer"]
        writer.getParam("filename").setValue(path)
        app.renderBlocking(writer, frame, frame)
        if not os.path.isfile(path):
            for node in (render, settings, retime, read, writer):
                message = node.getPersistentMessage() or ""
                if message:
                    report("NOTE %s: %s" % (node.getScriptName(), message))
            return None
        report("SHOT " + path)
        return path

    def column_centres(width):
        return [int(round(width / 2.0 + (i - (INSTANCES - 1) / 2.0) * SPACING * PIXELS_PER_UNIT)) for i in range(INSTANCES)]

    def blade_masks(path):
        """One set per instance column of the (row, column offset) of its pixels that are not the
        background, which is the median colour of the image border; or None when the image cannot be
        read."""
        image = QImage(path)
        if image.isNull():
            return None
        width = image.width()
        height = image.height()
        edge = []
        for x in range(0, width, 4):
            edge.append(image.pixelColor(x, 0))
            edge.append(image.pixelColor(x, height - 1))
        for y in range(0, height, 4):
            edge.append(image.pixelColor(0, y))
            edge.append(image.pixelColor(width - 1, y))

        def median(values):
            values = sorted(values)
            return values[len(values) // 2]

        bg = [median([c.red() for c in edge]), median([c.green() for c in edge]),
              median([c.blue() for c in edge]), median([c.alpha() for c in edge])]
        columns = []
        for cx in column_centres(width):
            hits = set()
            for y in range(height):
                for x in range(max(0, cx - COLUMN_HALF_WIDTH), min(width, cx + COLUMN_HALF_WIDTH)):
                    c = image.pixelColor(x, y)
                    if max(abs(c.red() - bg[0]), abs(c.green() - bg[1]), abs(c.blue() - bg[2]),
                           abs(c.alpha() - bg[3])) > BACKGROUND_TOLERANCE:
                        hits.add((y, x - cx))
            columns.append(hits)
        return columns

    def blade_pixels(column):
        return len(column)

    def widened(column):
        return set((y + dy, x + dx) for y, x in column
                   for dy in range(-EDGE_SLACK, EDGE_SLACK + 1) for dx in range(-EDGE_SLACK, EDGE_SLACK + 1))

    def pair_differences(masks):
        wide = [widened(m) for m in masks]
        return [len(masks[i] - wide[j]) + len(masks[j] - wide[i])
                for i in range(len(masks)) for j in range(i + 1, len(masks))]

    def judge(label, path, in_step):
        masks = blade_masks(path)
        if masks is None:
            check(False, "%s: the render could be read" % label)
            return
        counts = [blade_pixels(m) for m in masks]
        report("NOTE %s: blade pixels per column %r" % (label, counts))
        check(min(counts) >= MIN_BLADE_PIXELS, "%s: every instance column holds a blade (smallest %d pixels)" % (label, min(counts)))
        diffs = pair_differences(masks)
        report("NOTE %s: pair differences %r" % (label, diffs))
        if in_step:
            check(max(diffs) <= SAME_TOLERANCE,
                  "%s: instances are in step, no two columns differ by more than %d pixels (most %d)" % (label, SAME_TOLERANCE, max(diffs)))
        else:
            differing = sum(1 for d in diffs if d >= DIFFER_MIN)
            check(differing >= MIN_DIFFERING_PAIRS * len(diffs),
                  "%s: at least half the pairs of instances are in different phases (%d of %d differ by %d pixels or more)"
                  % (label, differing, len(diffs), DIFFER_MIN))
            check(max(diffs) >= MIN_SPREAD, "%s: the most different pair differs by %d pixels or more (most %d)" % (label, MIN_SPREAD, max(diffs)))

    def read_stage(frame):
        path = os.path.join(work_dir, "m791_retime_instances_probe.usda")
        probe.disconnectInput(0)
        require(probe.connectInput(0, retime), "connect the probe writer to the USDRetimeInstances")
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def check_stage():
        stage = read_stage(1)
        require(stage is not None, "the probe writer flattened the retimed scene")
        instancer = UsdGeom.PointInstancer.Get(stage, INSTANCER)
        require(bool(instancer), "the flattened scene has the point instancer at " + INSTANCER)
        targets = instancer.GetPrototypesRel().GetTargets()
        indices = list(instancer.GetProtoIndicesAttr().Get(Usd.TimeCode(1)) or [])
        report("NOTE prototypes %r, protoIndices %r" % ([str(t) for t in targets], indices))
        check(len(targets) > 1, "the instancer has retimed prototypes next to its own (%d prototypes)" % len(targets))
        check(len(indices) == INSTANCES, "the instancer still has %d instances (%d)" % (INSTANCES, len(indices)))
        check(all(0 <= i < len(targets) for i in indices), "every protoIndex names a prototype")
        distinct = len(set(indices))
        check(distinct >= MIN_DISTINCT_PROTOTYPES,
              "the instances use at least %d distinct prototypes (%d)" % (MIN_DISTINCT_PROTOTYPES, distinct))
        container = stage.GetPrimAtPath(INSTANCER + "/RetimedPrototypes")
        copies = len(container.GetChildren()) if container else 0
        check(copies >= 2, "RetimedPrototypes holds the retimed copies (%d)" % copies)

    def main():
        section("stage")
        check_stage()

        set_size(RENDER_SIZE)
        camera = settings.getParam("camera")
        require(camera is not None, "the settings node has a Camera parameter")
        ok = yield ("until", lambda: "/World/Cam" in choice_options(camera), POLL_TIMEOUT_S)
        check(ok and choose(camera, "/World/Cam"), "the settings' Camera menu lists /World/Cam (%r)" % (choice_options(camera),))
        renderer = settings.getParam("defaultRenderer")
        require(renderer is not None, "the settings node has a Default Renderer parameter")

        for name, renderer_id in RENDERERS:
            section(name)
            if not choose(renderer, renderer_id):
                check(False, "%s is listed by the Default Renderer menu (%r)" % (name, choice_options(renderer)))
                continue
            samples = param_named(settings, name + "Samples", name + "PixelSamples")
            if samples is not None:
                samples.set(16)
            prefix = "m791_retime_instances_%s" % name

            settings.disconnectInput(0)
            require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
            yield ("sleep", SETTLE_MS)
            base = render_frame(prefix + "_without", BASE_FRAME)
            if base is None:
                check(False, "%s: the render without the node wrote an image" % name)
            else:
                judge("%s without the node, frame %d" % (name, BASE_FRAME), base, True)

            settings.disconnectInput(0)
            require(settings.connectInput(0, retime), "connect the USDRenderSettings to the USDRetimeInstances")
            yield ("sleep", SETTLE_MS)
            for frame in FRAMES:
                path = render_frame("%s_f%d" % (prefix, frame), frame)
                if path is None:
                    check(False, "%s: the render with the node at frame %d wrote an image" % (name, frame))
                    continue
                judge("%s with the node, frame %d" % (name, frame), path, False)

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
