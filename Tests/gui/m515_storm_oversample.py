"""USDRender's Samples and Motion Blur on Storm, with the shutter set through USDCamera's Shutter and
Shutter Position.

Graph: USDCard (turned 17 degrees, translate x animated from -1.5 at frame 1 to 1.5 at frame 11) and
USDCamera (at z 5) into USDMerge, into USDRenderSettings (the USDCamera, 480x270, Default Renderer
Storm), into USDRender (Headlight on), viewed in Viewer1 at frame 6 and written by a Write. In a
1920x1080 window the script:
  - checks USDRender's Samples (default 1, minimum 1) and Motion Blur (default off) knobs, their labels,
    and that both are enabled on Storm;
  - sets the camera's Shutter to 1 at Shutter Position Centred: Shutter Open and Close show -0.5 and 0.5;
  - writes Samples 1, Samples 16 and Samples 16 with Motion Blur, and checks that Samples 16 has more
    partly covered pixels than Samples 1 and that Motion Blur smears the moving card over more still;
  - turns on the settings' Disable Motion Blur: no closed-shutter warning; turns it off, closes the
    camera's shutter (Shutter 0): USDRender warns that the shutter is closed;
  - with Samples 64 and Motion Blur on in the viewer, moves the camera so the card leaves the centre:
    the viewer repaints without the card, the render having restarted on the new camera, with no error.

Screenshots: m515-render-panel.png, m515-camera-shutter.png, m515-samples-1-edge.png and
m515-samples-16-edge.png (edge crops of the written frames, enlarged), m515-samples-1.png,
m515-samples-16.png, m515-motion-blur.png (written frames), m515-viewer-motion-blur.png and
m515-viewer-restarted.png (full window).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
RENDER_TIMEOUT_S = 120.0
SETTLE_MS = 700
STORM_ID = "HdStormRendererPlugin"
SIZE = (480, 270)
FRAME = 6
FIRST_FRAME = 1
LAST_FRAME = 11
CARD_TRAVEL = 1.5
CARD_TURN = 17.0
CAMERA_Z = 5.0
EDGE_CROP = 48
EDGE_ZOOM = 6
PARTIAL_LOW = 0.15
PARTIAL_HIGH = 0.85
LIT = 24
DARK = 12

try:
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QImage
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest as gt
    from guitest import check, report, require, section

    # Wrappers whose children are used later: a child's wrapper dies with its parent's.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, wanted):
        """Sets a choice parameter to the first entry whose id contains wanted, ignoring case."""
        for i, o in enumerate(options(p)):
            if wanted.lower() in o.lower():
                p.set(i)
                return True
        return False

    def connect_free(node, source):
        for i in range(node.getMaxInputCount()):
            if node.getInput(i) is None:
                return node.connectInput(i, source)
        return False

    card = make("USDCard", 0, 0)
    camera = make("USDCamera", 200, 0)
    merge = make("USDMerge", 0, 150)
    settings = make("USDRenderSettings", 0, 300)
    render = make("USDRender", 0, 450)
    viewer = app.getNode("Viewer1") or app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 600)

    def main_gui():
        guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def activate_main_window():
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
            gui.raise_()
        QApplication.processEvents()

    def node_panel(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return hold(panel)
                if label in (panel.windowTitle() or ""):
                    return hold(panel)
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        """Steps that open node's settings panel on its own, retrying once; returns whether it opened.
        showSelectedNodeSettingsPanel does nothing unless node is the only selected node."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            activate_main_window()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is None or not QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel"):
                report("NOTE showSelectedNodeSettingsPanel was not invoked (attempt %d)" % (attempt + 1))
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def fit_viewer():
        for tab in gt.widgets_of("ViewerTab"):
            if tab.isVisible():
                QMetaObject.invokeMethod(tab, "centerViewer")
                break
        QApplication.processEvents()

    _py = {}

    def seek(frame):
        if "v" not in _py:
            _py["v"] = app.getViewer(viewer.getScriptName())
        require(_py["v"] is not None, "the viewer has a Python handle")
        _py["v"].seek(frame)

    def messages():
        text = "\n".join(str(n.getPersistentMessage() or "") for n in (render, settings))
        return text + "\n" + "\n".join(gt.viewer_messages())

    def errors():
        # CI renders on the CPU, so the viewer always carries warnings; only errors fail a check.
        return [m for m in gt.viewer_messages() if " warning:" not in m.split("\n")[0]]

    def render_frame(name):
        """Writes frame FRAME to OUT/<name>.png; returns the QImage, or None if nothing was written."""
        path = os.path.join(gt.OUT, name + ".png")
        if os.path.exists(path):
            os.remove(path)
        if "writer" not in _py:
            _py["writer"] = app.createWriter(path)
            require(_py["writer"] is not None, "create a Write")
            _py["writer"].setPosition(200, 600)
            require(_py["writer"].connectInput(0, render), "connect the Write to USDRender1")
        _py["writer"].getParam("filename").setValue(path)
        app.renderBlocking(_py["writer"], FRAME, FRAME)
        if not os.path.isfile(path):
            report("NOTE %s was not written; messages %r" % (path, messages().strip()))
            return None
        report("SHOT " + path)
        image = QImage(path)
        return None if image.isNull() else image

    def brightness(image, x, y):
        c = image.pixelColor(x, y)
        return max(c.red(), c.green(), c.blue())

    def partly_covered(image):
        """How many pixels lie between the background and the card's centre brightness."""
        full = brightness(image, image.width() // 2, image.height() // 2)
        if full < LIT:
            return -1
        count = 0
        for y in range(image.height()):
            for x in range(image.width()):
                b = brightness(image, x, y)
                if PARTIAL_LOW * full < b < PARTIAL_HIGH * full:
                    count += 1
        return count

    def save_edge_crop(image, name):
        """Saves an enlarged crop around the card's right edge on the middle row."""
        y = image.height() // 2
        full = brightness(image, image.width() // 2, y)
        edge = next((x for x in range(image.width() - 1, -1, -1) if brightness(image, x, y) > full / 2),
                    image.width() // 2)
        half = EDGE_CROP // 2
        left = min(max(edge - half, 0), image.width() - EDGE_CROP)
        top = min(max(y - half, 0), image.height() - EDGE_CROP)
        crop = image.copy(left, top, EDGE_CROP, EDGE_CROP).scaled(
            EDGE_CROP * EDGE_ZOOM, EDGE_CROP * EDGE_ZOOM, Qt.IgnoreAspectRatio, Qt.FastTransformation)
        path = os.path.join(gt.OUT, name)
        if crop.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save " + path)

    def centre_lit():
        colour = gt.viewer_centre_colour()
        return colour is not None and max(colour) > LIT

    def centre_dark():
        colour = gt.viewer_centre_colour()
        return colour is not None and max(colour) < DARK

    def steps():
        section("setup")
        translate = param(card, "translate")
        translate.setValueAtTime(-CARD_TRAVEL, FIRST_FRAME, 0)
        translate.setValueAtTime(CARD_TRAVEL, LAST_FRAME, 0)
        param(card, "rotate").set(0.0, 0.0, CARD_TURN)
        param(camera, "translate").set(0.0, 0.0, CAMERA_Z)
        require(connect_free(merge, card), "connect USDCard1 to USDMerge1")
        require(connect_free(merge, camera), "connect USDCamera1 to USDMerge1")
        require(settings.connectInput(0, merge), "connect USDMerge1 to USDRenderSettings1")
        require(render.connectInput(0, settings), "connect USDRenderSettings1 to USDRender1")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect Viewer1 to USDRender1")
        require(choose(param(settings, "defaultRenderer"), STORM_ID), "the Default Renderer menu offers Storm")
        param(settings, "NatronParamFormatSize").set(SIZE[0], SIZE[1])
        param(render, "headlight").set(True)
        cam = param(settings, "camera")
        ok = yield ("until", lambda: any("usdcamera" in o.lower() for o in options(cam)), POLL_TIMEOUT_S)
        report("NOTE camera options %r" % options(cam))
        require(ok and choose(cam, "usdcamera"), "the settings' Camera menu lists USDCamera1")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        seek(FRAME)
        gt.close_all_panels()
        fit_viewer()

        section("knobs")
        samples = param(render, "samples")
        motion_blur = param(render, "motionBlur")
        check(str(samples.getLabel()) == "Samples", "Samples is labelled Samples (%r)" % samples.getLabel())
        check(str(motion_blur.getLabel()) == "Motion Blur", "Motion Blur is labelled Motion Blur (%r)" % motion_blur.getLabel())
        check(samples.getDefaultValue() == 1 and samples.get() == 1, "Samples defaults to 1 (%r)" % samples.get())
        check(samples.getMinimum() == 1, "Samples has a minimum of 1 (%r)" % samples.getMinimum())
        check(not motion_blur.getDefaultValue() and not motion_blur.get(), "Motion Blur defaults to off")
        yield ("sleep", SETTLE_MS)
        check(samples.getIsEnabled() and motion_blur.getIsEnabled(),
              "Samples and Motion Blur are enabled on Storm (%r, %r)" % (samples.getIsEnabled(), motion_blur.getIsEnabled()))
        opened = yield from open_panel(render)
        check(opened, "the USDRender1 panel opens")
        if opened:
            yield ("sleep", SETTLE_MS)
            gt.shot("m515-render-panel.png")

        section("camera shutter")
        shutter = param(camera, "shutter")
        position = param(camera, "shutterPosition")
        require(choose(position, "centred"), "Shutter Position offers Centred (%r)" % options(position))
        shutter.set(1.0)
        yield ("sleep", SETTLE_MS)
        shown = (param(camera, "shutterOpen").get(), param(camera, "shutterClose").get())
        check(abs(shown[0] + 0.5) < 1e-6 and abs(shown[1] - 0.5) < 1e-6,
              "Shutter 1 Centred shows Shutter Open -0.5 and Close 0.5 (%r)" % (shown,))
        opened = yield from open_panel(camera)
        check(opened, "the USDCamera1 panel opens")
        if opened:
            yield ("sleep", SETTLE_MS)
            gt.shot("m515-camera-shutter.png")
        gt.close_all_panels()

        section("samples")
        single = render_frame("m515-samples-1")
        check(single is not None, "Samples 1 writes a frame")
        samples.set(16)
        smoothed = render_frame("m515-samples-16")
        check(smoothed is not None, "Samples 16 writes a frame")
        motion_blur.set(True)
        blurred = render_frame("m515-motion-blur")
        check(blurred is not None, "Samples 16 with Motion Blur writes a frame")
        if single is not None and smoothed is not None:
            save_edge_crop(single, "m515-samples-1-edge.png")
            save_edge_crop(smoothed, "m515-samples-16-edge.png")
            a, b = partly_covered(single), partly_covered(smoothed)
            check(a >= 0 and b > a, "Samples 16 has more partly covered pixels than Samples 1 (%d, %d)" % (a, b))
            if blurred is not None:
                c = partly_covered(blurred)
                check(c > b + SIZE[1], "Motion Blur smears the moving card over more pixels (%d, still %d)" % (c, b))
        check("closed" not in messages(), "an open shutter gives no closed-shutter warning")

        section("disable motion blur")
        disable = param(settings, "disableMotionBlur")
        disable.set(True)
        still = render_frame("m515-disable-motion-blur")
        check(still is not None, "Disable Motion Blur writes a frame")
        check("closed" not in messages(), "Disable Motion Blur gives no closed-shutter warning (%r)" % messages().strip())
        disable.set(False)
        shutter.set(0.0)
        closed = render_frame("m515-closed-shutter")
        check(closed is not None, "a closed shutter still writes a frame")
        ok = yield ("until", lambda: "closed" in messages(), POLL_TIMEOUT_S)
        check(ok, "a closed shutter with Motion Blur on warns (%r)" % messages().strip())
        shutter.set(1.0)

        section("restart")
        samples.set(64)
        fit_viewer()
        ok = yield ("until", centre_lit, RENDER_TIMEOUT_S)
        check(ok, "the viewer shows the card at Samples 64 with Motion Blur (%r)" % (gt.viewer_centre_colour(),))
        gt.shot("m515-viewer-motion-blur.png")
        samples.set(63)
        yield ("sleep", 100)
        param(camera, "translate").set(0.0, 3.0 * CAMERA_Z, CAMERA_Z)
        ok = yield ("until", centre_dark, RENDER_TIMEOUT_S)
        check(ok, "moving the camera mid-render repaints the viewer without the card (%r)" % (gt.viewer_centre_colour(),))
        check(samples.get() == 63, "Samples keeps the value set during the render (%r)" % samples.get())
        check(not errors(), "the viewer shows no error (%r)" % (errors(),))
        gt.shot("m515-viewer-restarted.png")

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
