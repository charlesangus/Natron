"""A node's error is replaced by a quiet info report once its input renders cleanly, and no
informational dialog or notification opens while USDToGeo and USDRender cook.

Graph: USDRead1 (a scene written to the work dir: the mesh /World/A, a camera /World/Cam, a typeless prim /World/Plain
that USDToGeo with No Traversal skips and reports) -> USDToGeo1 -> GeoToUSD1 (Scene input from USDRead1) ->
USDRender1; Viewer1 on USDToGeo1, then on USDRender1.

Checks:
 1. USDToGeo1 with a malformed Prim Pattern shows an error, and no modal dialog is open;
 2. with the pattern fixed, USDToGeo1's error is replaced by an info report stored on the node
    that lists the skipped /World/Plain, no modal dialog is open, and no notification titled
    after USDToGeo1 was posted;
 3. a USDWrite cook of the GeoToUSD1 and a .pfm Write cook of USDRender1, each blocking the main
    thread, leave no modal dialog open, USDToGeo1 without an error and USDRender1 with its
    "Rendered on" report stored on the node;
 4. over the whole run no notification is titled after USDToGeo1, GeoToUSD1 or USDRender1.

Run through Tests/gui/run-gui-test.sh. Results.txt goes to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
FRAME = 1
BAD_PATTERN = "/World/("
GOOD_PATTERN = "/World/*"

SCENE = """#usda 1.0

def Xform "World"
{
    def Mesh "A"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    }

    def "Plain"
    {
    }

    def Camera "Cam"
    {
        float focalLength = 18
        float horizontalAperture = 20.955
        float verticalAperture = 20.955
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
"""

try:
    import NatronEngine
    from PySide6.QtWidgets import QApplication, QMessageBox

    import notification_common as nc
    from guitest import OUT, check, node_error, plugin_problem, report, require, run, section, viewer_up

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    scene_path = os.path.join(work_dir, "m641_scene.usda")
    with open(scene_path, "w") as f:
        f.write(SCENE)

    MessageType = NatronEngine.Natron.MessageTypeEnum

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def dialogs_open():
        """The titles of every open modal widget or visible message box."""
        found = []
        modal = QApplication.activeModalWidget()
        if modal is not None:
            found.append(modal.windowTitle() or modal.metaObject().className())
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMessageBox) and w.isVisible():
                found.append(w.windowTitle() or "QMessageBox")
        return found

    def check_no_dialog(label):
        QApplication.processEvents()
        open_dialogs = dialogs_open()
        check(not open_dialogs, "%s: no dialog is open (%r)" % (label, open_dialogs))

    def message_type(node):
        return node.getPersistentMessageType()

    def check_no_node_notification(label, nodes):
        names = [n.getLabel() for n in nodes]
        yield from nc.open_history()
        titles = nc.titles()
        yield from nc.close_history()
        report("NOTE notification titles %s: %r" % (label, titles))
        posted = [t for t in titles if t in names]
        check(not posted, "%s: no notification is titled after %r (got %r)" % (label, names, posted))

    read = make("USDRead", 0, 0)
    read.getParam("filename").setValue(scene_path)
    to_geo = make("USDToGeo", 0, 100)
    to_geo.getParam("primPattern").setValue(BAD_PATTERN)
    # The default Gprims traversal walks past the typeless /World/Plain without reading it, so
    # only No Traversal takes each matched prim itself and reports the one it cannot read.
    to_geo.getParam("traversal").setValue(0)
    to_usd = make("GeoToUSD", 0, 200)
    render = make("USDRender", 0, 300)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 420)

    require(to_geo.connectInput(0, read), "connect USDToGeo1 to USDRead1")
    require(to_usd.connectInput(0, to_geo), "connect GeoToUSD1's Geometry input to USDToGeo1")
    require(to_usd.connectInput(1, read), "connect GeoToUSD1's Scene input to USDRead1")
    require(render.connectInput(0, to_usd), "connect USDRender1 to GeoToUSD1")

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 300, 200)
    probe.getParam("exportMode").setValue(1)
    require(probe.connectInput(0, to_usd), "connect the probe USDWrite to GeoToUSD1")
    probe_path = os.path.join(work_dir, "m641_probe.usda")
    probe.getParam("filename").setValue(probe_path)

    def steps():
        yield ("sleep", SETTLE_MS)
        yield from nc.clear_history()

        section("error")
        require(viewer.connectInput(0, to_geo), "connect the Viewer to USDToGeo1")
        ok = yield ("until", lambda: bool(node_error(to_geo)), POLL_TIMEOUT_S)
        require(ok, "USDToGeo1 shows an error for the malformed pattern (%r)" % (to_geo.getPersistentMessage(),))
        check(message_type(to_geo) != MessageType.eMessageTypeInfo,
              "the message is not an info report (type %r)" % (message_type(to_geo),))
        report("NOTE USDToGeo1 message: %r" % (to_geo.getPersistentMessage(),))
        check_no_dialog("while the error is shown")

        section("clean render")
        to_geo.getParam("primPattern").setValue(GOOD_PATTERN)
        ok = yield ("until", lambda: not node_error(to_geo), POLL_TIMEOUT_S)
        require(ok, "USDToGeo1's error is cleared once the pattern is fixed (%r)" % (to_geo.getPersistentMessage(),))
        ok = yield ("until", lambda: bool(to_geo.getPersistentMessage()), POLL_TIMEOUT_S)
        message = to_geo.getPersistentMessage() or ""
        report("NOTE USDToGeo1 message after the fix: %r" % (message,))
        check(ok and bool(message), "USDToGeo1 keeps an info report on the node")
        check(message_type(to_geo) == MessageType.eMessageTypeInfo,
              "the stored message is an info report (type %r)" % (message_type(to_geo),))
        check("/World/Plain" in message, "the info report names the skipped /World/Plain (%r)" % (message,))
        check_no_dialog("after the clean render")
        yield ("sleep", SETTLE_MS)
        check_no_dialog("after the info report settles")
        yield from check_no_node_notification("after the clean render", [to_geo])

        section("cooks")
        if os.path.exists(probe_path):
            os.remove(probe_path)
        app.renderBlocking(probe, FRAME, FRAME)
        check(os.path.isfile(probe_path), "the USDToGeo cook writes the probe stage")
        check_no_dialog("after the USDToGeo cook")
        check(not node_error(to_geo), "USDToGeo1 shows no error after the cook (%r)" % (to_geo.getPersistentMessage(),))

        image_path = os.path.join(work_dir, "m641_render.pfm")
        if os.path.exists(image_path):
            os.remove(image_path)
        writer = app.createWriter(image_path)
        require(writer is not None, "create a .pfm writer")
        writer.setPosition(300, 300)
        require(writer.connectInput(0, render), "connect the writer to USDRender1")
        writer.getParam("filename").setValue(image_path)
        app.renderBlocking(writer, FRAME, FRAME)
        rendered = render.getPersistentMessage() or ""
        report("NOTE USDRender1 message: %r" % (rendered,))
        check(os.path.isfile(image_path), "the USDRender cook writes an image")
        check("Rendered on" in rendered, "USDRender1 keeps its render report on the node (%r)" % (rendered,))
        check_no_dialog("after the USDRender cook")

        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer to USDRender1")
        ok = yield ("until", lambda: viewer_up(), STARTUP_TIMEOUT_S)
        check(ok, "the viewer shows the USDRender")
        yield ("sleep", SETTLE_MS)
        check_no_dialog("after the viewer cooks USDRender")
        yield from check_no_node_notification("after every cook", [to_geo, to_usd, render])

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
