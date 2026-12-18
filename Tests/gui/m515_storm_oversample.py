"""Storm's Samples and Motion Blur on USDRenderSettings' Storm tab, with the shutter set through
USDCamera's Shutter and Shutter Position.

Graph: USDCard (turned 17 degrees, translate x animated from -1.5 at frame 1 to 1.5 at frame 11) and
USDCamera (at z 5) into USDMerge, into USDRenderSettings (the USDCamera, 480x270, Default Renderer
Storm), into USDRender (Headlight on), viewed in Viewer1 at frame 6 and written by a Write. In a
1920x1080 window the script:
  - checks the settings' Samples (stormSamples, default 1, minimum 1) and Motion Blur (stormMotionBlur,
    default off) knobs, their labels, that both are in the Storm tab's Settings group and that USDRender
    has no Samples or Motion Blur of its own;
  - sets the camera's Shutter to 1 at Shutter Position Centred: Shutter Open and Close show -0.5 and 0.5;
  - writes Samples 1, Samples 16 and Samples 16 with Motion Blur, and checks that Samples 16 has more
    partly covered pixels than Samples 1, and that on the middle row Motion Blur spreads each edge of
    the moving card over the distance it travels while the shutter is open;
  - turns on the settings' Disable Motion Blur: no closed-shutter warning; turns it off, closes the
    camera's shutter (Shutter 0): USDRender warns that the shutter is closed;
  - with Motion Blur on in the viewer, sets Samples 64 and, once the viewer shows that render under
    way, moves the camera so the card leaves the centre: the Samples 64 render through the unmoved
    camera stops, so the viewer goes from the sharp Samples 1 frame straight to the moved camera's,
    never showing the motion-blurred card that render would have finished; once the viewer settles it
    shows, as the frame written through the moved camera does, no card at the centre, and no error.

Screenshots: m515-render-panel.png (the USDRenderSettings panel's Storm tab), m515-camera-shutter.png, m515-samples-1-edge.png and
m515-samples-16-edge.png (edge crops of the written frames, enlarged), m515-samples-1.png,
m515-samples-16.png, m515-motion-blur.png, m515-moved-camera.png (written frames),
m515-viewer-before-restart.png and m515-viewer-restarted.png (full window).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import re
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
RAMP_SHARE = 0.5
STILL_RAMP_MAX = 3
STEADY_GRABS = 3
STEADY_POLL_MS = 300
FRAME_POLL_MS = 100

try:
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QPushButton, QTabWidget

    import NatronEngine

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

    def panel_tabs(node):
        panel = node_panel(node)
        if panel is None:
            return None
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return hold(tabs[0]) if tabs else None

    def tab_texts(node):
        tabs = panel_tabs(node)
        return [tabs.tabText(i).replace("&", "") for i in range(tabs.count())] if tabs is not None else []

    def show_tab(node, names):
        """Shows the first tab of node's panel whose label is one of names (case-insensitive);
        returns its label, or None."""
        tabs = panel_tabs(node)
        if tabs is None:
            return None
        wanted = [n.lower() for n in names]
        for i in range(tabs.count()):
            text = tabs.tabText(i).replace("&", "")
            if text.lower() in wanted:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return text
        return None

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

    def edge_ramps(image, y):
        """Walking out from the centre of row y, which the card covers, to either side: how many pixels
        lie between the background and the centre's brightness before the background, and how many
        are brighter than half the centre. None when the centre is not lit."""
        full = brightness(image, image.width() // 2, y)
        if full < LIT:
            return None
        ramps = []
        covered = 0
        for step in (-1, 1):
            ramp = 0
            x = image.width() // 2
            while 0 <= x < image.width():
                b = brightness(image, x, y)
                if b <= PARTIAL_LOW * full:
                    break
                if b < PARTIAL_HIGH * full:
                    ramp += 1
                if b > full / 2:
                    covered += 1
                x += step
            ramps.append(ramp)
        return ramps[0], ramps[1], covered

    def pixels_per_unit():
        """Image pixels per scene unit at the card, the camera's aperture expanded to the frame as
        the settings' default conform policy does."""
        focal = param(camera, "focalLength").get()
        across = param(camera, "horizontalAperture").get() / focal * CAMERA_Z
        up = param(camera, "verticalAperture").get() / focal * CAMERA_Z
        return min(SIZE[0] / across, SIZE[1] / up)

    def blurred_ramp_bounds(shutter_frames, samples_count):
        """The fewest and most partly covered pixels each blurred edge of the card gives on a row.
        The card's edges at the first and last sub-frame lie (n - 1) / n of its travel over the shutter
        apart. Whatever the curve from scene-linear to the screen or file, the brightness band holds
        a large share of that ramp, never more than all of it, and a pixel either side for jitter."""
        translate = param(card, "translate")
        speed = (translate.getValueAtTime(FRAME + 1, 0) - translate.getValueAtTime(FRAME - 1, 0)) / 2.0
        travel = abs(speed) * shutter_frames * pixels_per_unit()
        spread = travel * (samples_count - 1) / samples_count
        return RAMP_SHARE * spread - 1, travel + 1

    def viewer_crop():
        visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if not visible:
            return None
        w = visible[0]
        QApplication.processEvents()
        top_left = w.mapToGlobal(w.rect().topLeft())
        return QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(
            top_left.x(), top_left.y(), w.width(), w.height())

    def refresh_icon_key():
        """The cache key of the icon on the viewer's refresh button, or None. Read while the child
        list is alive: PySide drops the wrapper of a widget found through it once the list goes."""
        for tab in gt.widgets_of("ViewerTab"):
            if not tab.isVisible():
                continue
            for b in tab.findChildren(QPushButton):
                try:
                    tip = " ".join(re.sub(r"<[^>]*>|&nbsp;|\xa0", " ", b.toolTip() or "").split())
                    if "new render" in tip:
                        return b.icon().cacheKey()
                except RuntimeError:
                    continue
        return None

    idle_icon = {}

    def viewer_rendering():
        """The viewer swaps its refresh button's icon while any render for it is under way."""
        key = refresh_icon_key()
        if key is None:
            return False
        idle_icon.setdefault("key", key)
        return key != idle_icon["key"]

    def settle():
        """Steps that wait until no render is under way for the viewer and it shows the same pixels
        STEADY_GRABS polls running; returns whether it did."""
        steady = 0
        last = viewer_crop()
        for _ in range(int(RENDER_TIMEOUT_S * 1000 / STEADY_POLL_MS)):
            if steady >= STEADY_GRABS:
                return True
            yield ("sleep", STEADY_POLL_MS)
            now = viewer_crop()
            steady = steady + 1 if (not viewer_rendering() and now is not None and now == last) else 0
            last = now
        return steady >= STEADY_GRABS

    def centre_lit():
        colour = gt.viewer_centre_colour()
        return colour is not None and max(colour) > LIT

    def centre_dark():
        colour = gt.viewer_centre_colour()
        return colour is not None and max(colour) < DARK

    def steps():
        section("setup")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        QApplication.processEvents()
        # Nothing feeds the viewer yet: the refresh button shows its idle icon.
        viewer_rendering()
        require("key" in idle_icon, "the viewer's refresh button is found")
        translate = param(card, "translate")
        translate.setValueAtTime(-CARD_TRAVEL, FIRST_FRAME, 0)
        translate.setValueAtTime(CARD_TRAVEL, LAST_FRAME, 0)
        # Linear, so that the knob's speed at the frame is the one USD interpolates between samples.
        linear = NatronEngine.Natron.KeyframeTypeEnum.eKeyframeTypeLinear
        for frame in (FIRST_FRAME, LAST_FRAME):
            translate.setInterpolationAtTime(frame, linear, 0)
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
        samples = param(settings, "stormSamples")
        motion_blur = param(settings, "stormMotionBlur")
        check(render.getParam("samples") is None and render.getParam("motionBlur") is None,
              "USDRender has no Samples or Motion Blur of its own")
        for p in (samples, motion_blur):
            parent = p.getParent()
            check(parent is not None and parent.getScriptName() == "stormSettings",
                  "%s is in the Storm tab's Settings group (%r)"
                  % (p.getScriptName(), parent.getScriptName() if parent is not None else None))
        check(str(samples.getLabel()) == "Samples", "Samples is labelled Samples (%r)" % samples.getLabel())
        check(str(motion_blur.getLabel()) == "Motion Blur", "Motion Blur is labelled Motion Blur (%r)" % motion_blur.getLabel())
        check(samples.getDefaultValue() == 1 and samples.get() == 1, "Samples defaults to 1 (%r)" % samples.get())
        check(samples.getMinimum() == 1, "Samples has a minimum of 1 (%r)" % samples.getMinimum())
        check(not motion_blur.getDefaultValue() and not motion_blur.get(), "Motion Blur defaults to off")
        yield ("sleep", SETTLE_MS)
        check(samples.getIsEnabled() and motion_blur.getIsEnabled(),
              "Samples and Motion Blur are enabled (%r, %r)" % (samples.getIsEnabled(), motion_blur.getIsEnabled()))
        opened = yield from open_panel(settings)
        check(opened, "the USDRenderSettings1 panel opens")
        if opened:
            shown_as = show_tab(settings, ("Storm", "GL"))
            check(shown_as is not None, "the USDRenderSettings1 panel has a Storm tab (%r)" % (tab_texts(settings),))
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
            still_row = edge_ramps(smoothed, SIZE[1] // 2)
            check(still_row is not None and max(still_row[:2]) <= STILL_RAMP_MAX,
                  "Samples 16 without Motion Blur leaves each edge of the card within %d pixels on the middle row (%r)"
                  % (STILL_RAMP_MAX, still_row))
            if blurred is not None:
                low, high = blurred_ramp_bounds(shutter.get(), samples.get())
                row = edge_ramps(blurred, SIZE[1] // 2)
                check(row is not None and all(low <= r <= high for r in row[:2]),
                      "Motion Blur spreads each edge of the card over %.1f to %.1f pixels on the middle row (%r)"
                      % (low, high, row))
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
        # Motion Blur stays on; one sample has no time to spread over, so the viewer shows the card sharp.
        samples.set(1)
        fit_viewer()
        ok = yield ("until", centre_lit, RENDER_TIMEOUT_S)
        check(ok, "the viewer shows the card at Samples 1 (%r)" % (gt.viewer_centre_colour(),))
        settled = yield from settle()
        check(settled, "the viewer settles on the Samples 1 frame")
        gt.shot("m515-viewer-before-restart.png")
        before = viewer_crop()
        sharp = edge_ramps(before, before.height() // 2) if before is not None else None
        written = edge_ramps(single, SIZE[1] // 2) if single is not None else None
        require(sharp is not None and written is not None and written[2] > 0,
                "the card's edges are measured on the viewer and on the written Samples 1 frame (%r, %r)"
                % (sharp, written))
        # Viewer pixels per written pixel, from the width the card covers on the middle row of each.
        zoom = float(sharp[2]) / written[2]
        low, _ = blurred_ramp_bounds(shutter.get(), 64)
        # Half way between the sharp edges and the narrowest the blurred ones can be.
        stale_ramp = max(sharp[:2]) + low * zoom / 2.0
        report("NOTE viewer zoom %.2f, sharp ramps %r, a ramp over %.1f is the old camera's blurred frame"
               % (zoom, sharp[:2], stale_ramp))

        samples.set(64)
        in_flight = yield ("until", viewer_rendering, POLL_TIMEOUT_S)
        require(in_flight, "the viewer shows the Samples 64 render under way")
        param(camera, "translate").set(0.0, 3.0 * CAMERA_Z, CAMERA_Z)
        check(viewer_rendering(), "the camera moved while the Samples 64 render was under way")

        # An edit keeps the oldest viewer render running unless the node aborts it. Finished, the
        # 64 passes through the old camera would reach the viewer, showing the card blurred until
        # the next frame replaced it.
        stale = []
        reached_moved = False
        for _ in range(int(RENDER_TIMEOUT_S * 1000 / FRAME_POLL_MS)):
            yield ("sleep", FRAME_POLL_MS)
            crop = viewer_crop()
            if crop is None:
                continue
            if brightness(crop, crop.width() // 2, crop.height() // 2) < DARK:
                reached_moved = True
                break
            row = edge_ramps(crop, crop.height() // 2)
            if row is not None and max(row[:2]) > stale_ramp:
                stale.append(row[:2])
        check(reached_moved, "the viewer reaches the frame through the moved camera")
        check(not stale, "the Samples 64 render through the unmoved camera stopped: the viewer never showed "
                         "its blurred card (%d grabs, ramps %r)" % (len(stale), stale[:3]))

        settled = yield from settle()
        check(settled, "the viewer settles after the camera moved")
        shown = gt.viewer_centre_colour()
        moved = render_frame("m515-moved-camera")
        require(moved is not None, "the frame through the moved camera writes")
        expected = brightness(moved, moved.width() // 2, moved.height() // 2)
        check(expected < DARK, "the moved camera does not see the card at the centre (%d)" % expected)
        check(shown is not None and max(shown) < DARK,
              "the viewer settles on the frame through the moved camera (viewer %r, written %d)" % (shown, expected))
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
