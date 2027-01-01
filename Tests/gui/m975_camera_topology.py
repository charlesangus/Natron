"""A camera added or replaced upstream re-renders USDRender and clears its no-camera error with no other edit.
Run through Tests/gui/run-gui-test.sh at 1920x1080."""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STEADY_S = 0.75
FORMAT_W = 320
FORMAT_H = 240
STORM_ID = "HdStormRendererPlugin"

try:
    from guitest import (check, finish, node_error, plugin_problem, report, require, run, section, shot,
                         viewer_centre_colour, viewer_messages, widgets_of)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    app.addFormat("m975Camera %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m975Camera" in o), len(format_options) - 1))

    sphere = make("USDSphere", 0, 0)
    light = make("USDLight", 400, 0)
    merge = make("USDMerge", 0, 100)
    settings = make("USDRenderSettings", 0, 200)
    render = make("USDRender", 0, 300)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    param(light, "primPath").set("/Key")
    require(merge.connectInput(0, sphere), "connect USDSphere1 to USDMerge1")
    require(merge.connectInput(2, light), "connect USDLight1 to USDMerge1")
    require(settings.connectInput(0, merge), "connect USDMerge1 to USDRenderSettings1")
    require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
    viewer.disconnectInput(0)
    require(viewer.connectInput(0, render), "connect Viewer1 to USDRender1")

    renderer = param(render, "renderer")
    ids = [str(renderer.getOption(i)) for i in range(len(renderer.getOptions()))]
    require(STORM_ID in ids, "USDRender1's Renderer offers Storm (%r)" % (ids,))
    renderer.set(ids.index(STORM_ID))

    def viewer_gl():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def no_camera_error_shown():
        return "camera" in node_error(render).lower() and any("camera" in m.lower() for m in viewer_messages())

    def steady_render(unlike=None):
        """True once USDRender has no error, the viewer shows no message and its image is current, with its
        centre colour unchanged for STEADY_S and other than unlike."""
        since = [0.0, None]

        def settled():
            v = viewer_gl()
            if v is None or bool(v.property("natronViewerStale")) or node_error(render) or viewer_messages():
                since[1] = None
                return False
            colour = viewer_centre_colour()
            if colour is None or (unlike is not None and colour == unlike):
                since[1] = None
                return False
            if colour != since[1]:
                since[0] = time.time()
                since[1] = colour
            return time.time() - since[0] >= STEADY_S

        return settled

    def add_camera(name, x, offset):
        cam = make("USDCamera", x, 100)
        param(cam, "primPath").set("/" + name)
        param(cam, "translate").set(offset, 0.0, 10.0)
        require(merge.connectInput(1, cam), "connect %s to USDMerge1" % cam.getLabel())
        return cam

    def steps():
        section("camera topology re-render")
        ok = yield ("until", lambda: viewer_gl() is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", no_camera_error_shown, POLL_TIMEOUT_S)
        require(ok, "with no camera, USDRender1 and the viewer show the no-camera error (node %r, viewer %r)"
                % (node_error(render), viewer_messages()))

        first = add_camera("CamA", 200, 0.0)
        ok = yield ("until", steady_render(), POLL_TIMEOUT_S)
        check(ok, "after a camera is connected, the viewer renders with no error (node %r, viewer %r)"
              % (node_error(render), viewer_messages()))
        shot("m975_camera_added.png")
        through_a = viewer_centre_colour()

        # CamB looks past the sphere, so only a render through it changes the centre colour.
        first.destroy()
        second = add_camera("CamB", 200, 3.0)
        report("NOTE replaced %s" % second.getLabel())
        camera_menu = param(settings, "camera")
        ok = yield ("until", lambda: camera_menu.getOption(camera_menu.getValue()) == "/CamB", POLL_TIMEOUT_S)
        check(ok, "after the camera is replaced, USDRenderSettings1's Camera names /CamB (%r)"
              % (camera_menu.getOptions(),))
        ok = yield ("until", steady_render(unlike=through_a), POLL_TIMEOUT_S)
        check(ok, "after the camera is replaced, the viewer renders through /CamB with no error (centre %r, was %r; "
              "node %r, viewer %r)" % (viewer_centre_colour(), through_a, node_error(render), viewer_messages()))
        shot("m975_camera_replaced.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
