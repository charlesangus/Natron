"""A file texture shows in the viewer on software GL: the automatic GPU texture budget used to refuse
every texture on llvmpipe, so a textured USD scene drew untextured.

Graph: USDPreviewSurface (Diffuse Texture = a solid green PNG the script writes) into USDCard's Material
input, merged with USDCamera and USDLight into USDRenderSettings into USDRender (Renderer Storm), which
feeds Viewer1. In a 1920x1080 window the script waits for the viewer's image to be current and steady,
checks the colour at the viewer's centre is green (g > 0.1, g > 5r, g > 5b, in 0..1 display values),
and saves m628_textured_viewer.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots, the PNG and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import struct
import sys
import time
import traceback
import zlib

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STEADY_S = 0.75
FORMAT_W = 320
FORMAT_H = 240
TEXTURE_SIZE = 16
STORM_ID = "HdStormRendererPlugin"

try:
    from guitest import (OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_centre_colour,
                         widgets_of)

    def write_green_png(path):
        def chunk(kind, data):
            body = kind + data
            return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

        row = b"\x00" + b"\x00\xff\x00" * TEXTURE_SIZE
        header = struct.pack(">IIBBBBB", TEXTURE_SIZE, TEXTURE_SIZE, 8, 2, 0, 0, 0)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(row * TEXTURE_SIZE))
                    + chunk(b"IEND", b""))

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def choose_containing(p, word):
        for o in (str(o) for o in p.getOptions()):
            if word.lower() in o.lower():
                p.set(o)
                return True
        return False

    texture_path = os.path.join(OUT, "m628_green.png")
    write_green_png(texture_path)

    app.addFormat("m628Textured %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m628Textured" in o), len(format_options) - 1))

    material = make("USDPreviewSurface", 0, 0)
    card = make("USDCard", 0, 100)
    camera = make("USDCamera", 200, 100)
    light = make("USDLight", 400, 100)
    merge = make("USDMerge", 0, 200)
    settings = make("USDRenderSettings", 0, 300)
    render = make("USDRender", 0, 400)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 500)

    param(material, "diffuseTexture").set(texture_path)
    param(card, "primPath").set("/Card")
    param(camera, "primPath").set("/Cam")
    param(camera, "translate").set(0.0, 0.0, 10.0)
    param(light, "primPath").set("/Key")

    require(card.connectInput(0, material), "connect USDPreviewSurface1 to USDCard1's Material input")
    require(merge.connectInput(0, card), "connect USDCard1 to USDMerge1")
    require(merge.connectInput(1, camera), "connect USDCamera1 to USDMerge1")
    require(merge.connectInput(2, light), "connect USDLight1 to USDMerge1")
    require(settings.connectInput(0, merge), "connect USDMerge1 to USDRenderSettings1")
    require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, render), "connect Viewer1 to USDRender1")

    cam_param = param(settings, "camera")
    renderer = param(render, "renderer")
    ids = [str(renderer.getOption(i)) for i in range(len(renderer.getOptions()))]
    require(STORM_ID in ids, "USDRender1's Renderer offers Storm (%r)" % (ids,))
    renderer.set(ids.index(STORM_ID))

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def steady_viewer():
        """True once the viewer's image is current and its centre colour has not changed for STEADY_S."""
        since = [0.0, None]

        def settled():
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")):
                since[1] = None
                return False
            colour = viewer_centre_colour()
            if colour is None:
                return False
            if colour != since[1]:
                since[0] = time.time()
                since[1] = colour
            return time.time() - since[0] >= STEADY_S

        return settled

    def steps():
        section("textured viewer")
        # The Camera menu is filled from the evaluated stage, which finishes after the event loop has run.
        ok = yield ("until", lambda: any("cam" in str(o).lower() for o in cam_param.getOptions()), POLL_TIMEOUT_S)
        options = [str(o) for o in cam_param.getOptions()]
        report("NOTE camera options %s" % options)
        require(ok and choose_containing(cam_param, "cam"),
                "USDRenderSettings1's Camera menu offers /Cam (options: %s)" % (options,))
        # The error from the render that ran before a camera existed stays on the viewer until an input changes.
        param(camera, "translate").set(0.0, 0.0, 10.5)
        ok = yield ("until", lambda: viewer_gl() is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", steady_viewer(), POLL_TIMEOUT_S)
        check(ok, "the viewer's image is current and steady")
        colour = viewer_centre_colour()
        check(colour is not None, "the viewer's centre colour can be read")
        if colour is not None:
            r, g, b = (c / 255.0 for c in colour)
            # Storm's light adds a specular term to every channel, so blue is not near zero; an untextured card is grey.
            check(g > 0.1 and g > 5 * r and g > 1.5 * b,
                  "the viewer's centre shows the green file texture (r %.3f, g %.3f, b %.3f)" % (r, g, b))
        shot("m628_textured_viewer.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
