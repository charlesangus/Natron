"""LensFlare from USD lights: a sphere light passing behind a card flares, is hidden, then flares again.

Graph: USDCard, USDLight (Sphere) and USDCamera into USDMerge; the USDMerge into USDRender and into
LensFlare's Scene input; USDRender's depth into LensFlare's Depth input; LensFlare into the Viewer.
The camera sits at z = 5 looking down -Z, the card is at z = 0 right of the axis, and the light is at
z = -2, keyed from the left of the frame at frame 1, to behind the card at frame 10, to past the card's
right edge at frame 20. The Controls page's own light is turned off, so every flare drawn is the USD
light's.

Checks:
 1. LensFlare has Scene and Depth inputs, and its USD page knobs, labelled by their script names.
 2. Sensor Size is disabled while the scene's camera drives it.
 3. With USD Lights off nothing is drawn: that frame is the dark reference.
 4. At frames 1 and 20 the light flares; at frame 10 the card hides it, so the flare all but vanishes.
 5. The flare at frame 20 is not the flare at frame 1: it follows the light.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m470_lensflare_usd_frame<N>.png for frames 1, 10
and 20, the viewer only.

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m470-gui Tests/gui/run-gui-test.sh Tests/gui/m470_lensflare_usd_lights.py <AppImage>
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 90.0
CHANGE_PICKUP_MS = 400
PLUGIN_ID = "LensFlare"
SCENE_INPUT_LABEL = "Scene"
DEPTH_INPUT_LABEL = "Depth"
INITIALISMS = ("usd",)
USD_KNOBS = ("usdLights", "camera", "lightPattern", "usdIntensityScale", "depthLayer", "occlusionSamples",
             "occlusionTolerance")
CAMERA_Z = 5.0
CARD_X = 1.0
CARD_SCALE = 0.5
LIGHT_Z = -2.0
LIGHT_RADIUS = 0.1
LIGHT_INTENSITY = 10.0
# Frame: the light's x. At z = -2 with the camera's default 50 mm lens it is left of the axis, behind
# the card and right of the card, still inside the frame.
LIGHT_KEYS = ((1, -1.5), (10, 1.4), (20, 2.3))
VISIBLE_FRAMES = (1, 20)
HIDDEN_FRAME = 10
LIT_THRESHOLD = 30
LIT_PIXELS_MIN = 8
# The hidden frame may keep a few pixels of noise, never more than this share of a visible frame's.
HIDDEN_SHARE_MAX = 0.1
MOVED_PIXELS_MIN = 8
FALLBACK_STEP = 2

try:
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    _held = []

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def viewer_widget():
        views = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return views[0] if views else None

    def grab_viewer():
        """(image, banner_bottom): the viewer's pixels, and the first row below its persistent-message
        banner (0 without one). None if there is no viewer."""
        w = viewer_widget()
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        banner = w.property("natronPersistentMessageRect")
        banner_bottom = banner.bottom() + 1 if banner is not None and banner.isValid() and not banner.isEmpty() else 0
        return (image.copy(origin.x(), origin.y(), w.width(), w.height()).convertToFormat(QImage.Format_RGBX8888),
                banner_bottom)

    def viewer_rendered():
        w = viewer_widget()
        return w is not None and not bool(w.property("natronViewerStale"))

    def wait_rendered(what):
        yield ("sleep", CHANGE_PICKUP_MS)
        ok = yield ("until", viewer_rendered, POLL_TIMEOUT_S)
        require(ok, "the viewer finished rendering %s within %d s (still stale)" % (what, int(POLL_TIMEOUT_S)))
        yield ("sleep", CHANGE_PICKUP_MS)
        ok = yield ("until", viewer_rendered, POLL_TIMEOUT_S)
        require(ok, "the viewer stayed rendered after %s" % what)

    def save_image(image, name):
        path = os.path.join(gt.OUT, name + ".png")
        if image is not None and image[0].save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def lit_pixels(grab, reference):
        """The set of (x, y) where grab's image differs from reference's by more than LIT_THRESHOLD, or
        None if either is missing. Rows under either grab's message banner are skipped: USDRender's
        warning banner only appears once LensFlare pulls the Depth input, so it is absent from the
        USD Lights off reference. Without numpy every other pixel of every other row is read."""
        if grab is None or reference is None or grab[0].size() != reference[0].size():
            return None
        image, top = grab[0], max(grab[1], reference[1])
        reference = reference[0]
        width, height = image.width(), image.height()
        try:
            import numpy

            def pixels(img):
                data = numpy.frombuffer(bytes(img.constBits())[:img.sizeInBytes()], numpy.uint8)
                return data.reshape(height, img.bytesPerLine())[:, :width * 4].reshape(height, width, 4)[:, :, :3].astype(numpy.int16)

            lit = numpy.abs(pixels(image) - pixels(reference)).sum(axis=2) > LIT_THRESHOLD
            lit[:top] = False
            ys, xs = numpy.nonzero(lit)
            return set(zip(xs.tolist(), ys.tolist()))
        except ImportError:
            pass
        da = bytes(image.constBits())[:image.sizeInBytes()]
        db = bytes(reference.constBits())[:reference.sizeInBytes()]
        stride = image.bytesPerLine()
        lit = set()
        for y in range(top, height, FALLBACK_STEP):
            for x in range(0, width, FALLBACK_STEP):
                i = y * stride + 4 * x
                if abs(da[i] - db[i]) + abs(da[i + 1] - db[i + 1]) + abs(da[i + 2] - db[i + 2]) > LIT_THRESHOLD:
                    lit.add((x, y))
        return lit

    def readable(script_name):
        """The label a script name reads as: words split at case changes, an initialism kept upper case."""
        words = re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])", " ", script_name).split()
        return " ".join(w.upper() if w.lower() in INITIALISMS else w[0].upper() + w[1:] for w in words)

    def set_zoom(text):
        """Picks text ("100%", "Fit"...) in the viewer's zoom menu."""
        for combo in gt.widgets_of("ComboBox"):
            try:
                if not combo.isVisible() or "Zoom:" not in (combo.toolTip() or ""):
                    continue
                items = [str(i).strip() for i in (combo.property("natronItems") or [])]
            except RuntimeError:
                continue
            if text in items:
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, items.index(text)))
                return True
            return check(False, "the zoom menu offers %s (%r)" % (text, items))
        return check(False, "found the viewer's zoom menu")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        _held.append(node)
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def choose(p, option_id):
        options = [str(o) for o in p.getOptions()]
        for i, o in enumerate(options):
            if o.lower().startswith(option_id):
                p.set(i)
                return True
        return check(False, "%s offers %s (%r)" % (p.getScriptName(), option_id, options))

    def input_named(node, label):
        for i in range(node.getMaxInputCount()):
            if node.getInputLabel(i) == label:
                return i
        return -1

    def seek(viewer, frame):
        app.getViewer(viewer.getScriptName()).seek(frame)

    def steps():
        gt.section("scene")
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        gt.close_all_panels()
        app.getProjectParam("frameRange").set(LIGHT_KEYS[0][0], LIGHT_KEYS[-1][0])

        card = make("USDCard", 0, 0)
        light = make("USDLight", 150, 0)
        camera = make("USDCamera", 300, 0)
        merge = make("USDMerge", 150, 120)
        render = make("USDRender", 300, 240)
        flare = make(PLUGIN_ID, 150, 360)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = make("Viewer", 150, 480)
        require(viewer is not None, "a Viewer exists")
        _held.append(viewer)

        param(camera, "translate").set(0.0, 0.0, CAMERA_Z)
        param(card, "translate").set(CARD_X, 0.0, 0.0)
        param(card, "uniformScale").set(CARD_SCALE)
        require(choose(param(light, "lightType"), "sphere"), "USDLight offers Sphere")
        param(light, "radius").set(LIGHT_RADIUS)
        param(light, "intensity").set(LIGHT_INTENSITY)
        light_translate = param(light, "translate")
        for frame, x in LIGHT_KEYS:
            light_translate.setValueAtTime(x, frame, 0)
            light_translate.setValueAtTime(0.0, frame, 1)
            light_translate.setValueAtTime(LIGHT_Z, frame, 2)

        for i, source in enumerate((card, light, camera)):
            require(merge.connectInput(i, source), "connect %s to the USDMerge" % source.getScriptName())
        require(render.connectInput(0, merge), "connect the USDMerge to the USDRender")

        scene_input = input_named(flare, SCENE_INPUT_LABEL)
        depth_input = input_named(flare, DEPTH_INPUT_LABEL)
        check(scene_input >= 0, "LensFlare has a Scene input")
        check(depth_input >= 0, "LensFlare has a Depth input")
        require(scene_input >= 0 and depth_input >= 0, "LensFlare's USD inputs exist")
        for name in USD_KNOBS:
            p = flare.getParam(name)
            check(p is not None, "the USD page has a %s knob" % name)
            if p is not None:
                check(p.getLabel() == readable(name), "%s is labelled by its script name (got %r)" % (name, p.getLabel()))

        for name, value in (("wavelengths", 3), ("minDivisions", 4), ("maxDivisions", 8)):
            param(flare, name).setValue(value)
        param(flare, "light1Enabled").setValue(False)
        usd_lights = param(flare, "usdLights")
        sensor = param(flare, "sensorSize")
        check(sensor.getIsEnabled(0), "Sensor Size is enabled with no scene connected")

        require(flare.connectInput(scene_input, merge), "connect the USDMerge to LensFlare's Scene input")
        require(flare.connectInput(depth_input, render), "connect the USDRender to LensFlare's Depth input")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, flare), "connect the Viewer to the LensFlare")
        ok = yield ("until", lambda: not sensor.getIsEnabled(0), POLL_TIMEOUT_S)
        check(ok, "Sensor Size is disabled while the scene's camera drives it")

        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        set_zoom("Fit")

        gt.section("frames")
        seek(viewer, LIGHT_KEYS[0][0])
        usd_lights.setValue(False)
        yield from wait_rendered("frame %d with USD Lights off" % LIGHT_KEYS[0][0])
        dark = grab_viewer()
        require(dark is not None, "grabbed the viewer with USD Lights off")
        usd_lights.setValue(True)
        ok = yield ("until", lambda: not sensor.getIsEnabled(0), POLL_TIMEOUT_S)
        check(ok, "Sensor Size is disabled again with USD Lights back on")

        lit = {}
        for frame, _ in LIGHT_KEYS:
            seek(viewer, frame)
            yield from wait_rendered("frame %d" % frame)
            if frame in VISIBLE_FRAMES:
                yield ("until", lambda: len(lit_pixels(grab_viewer(), dark) or ()) >= LIT_PIXELS_MIN, POLL_TIMEOUT_S)
            image = grab_viewer()
            lit[frame] = lit_pixels(image, dark) or set()
            report("NOTE frame %d: %d lit pixels" % (frame, len(lit[frame])))
            save_image(image, "m470_lensflare_usd_frame%d" % frame)

        for frame in VISIBLE_FRAMES:
            check(len(lit[frame]) >= LIT_PIXELS_MIN, "the light flares at frame %d (%d lit pixels, want %d)"
                  % (frame, len(lit[frame]), LIT_PIXELS_MIN))
        fewest = min(len(lit[f]) for f in VISIBLE_FRAMES)
        check(len(lit[HIDDEN_FRAME]) <= HIDDEN_SHARE_MAX * fewest,
              "the card hides the light at frame %d (%d lit pixels, want at most %d)"
              % (HIDDEN_FRAME, len(lit[HIDDEN_FRAME]), int(HIDDEN_SHARE_MAX * fewest)))
        moved = len(lit[VISIBLE_FRAMES[0]] ^ lit[VISIBLE_FRAMES[1]])
        check(moved >= MOVED_PIXELS_MIN, "the flare follows the light from frame %d to %d (%d pixels differ)"
              % (VISIBLE_FRAMES[0], VISIBLE_FRAMES[1], moved))

        flare.destroy()
        yield ("sleep", 200)

    gt.run(steps())
except Exception:
    import traceback
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
