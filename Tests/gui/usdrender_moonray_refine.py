"""MoonRay refinement in the 2D viewer: a USDRender on MoonRay shows each new image its session sends,
including several at one sample count.

Graph: USDRead(scene-moonray-looks-sphere.usda) into USDRenderSettings (Default Renderer MoonRay,
pixel samples 2, light and BSDF samples 8 so the render stays in flight for several images) into
USDRender with Progressive on into Viewer1. The step is the count in the "N / M samples" text the
viewer draws, read from the ViewerGL's "natronRefinementOverlay" property; the image is the viewer's
pixels on screen. If MoonRay is not available the run is skipped with a PASS line. It checks:
  - at least three distinct displayed images come before the counter disappears;
  - at least two of them share a sample count;
  - screenshots of the viewer on the first, second and third distinct image are saved.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import hashlib
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
# Wall-clock seconds: a 640x360 MoonRay render on a CI runner takes minutes.
REFINE_TIMEOUT_S = 600.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
SAMPLE_MS = 20
SIZE = (640, 360)
MOONRAY_ID = "HdMoonrayRendererPlugin"
CAMERA = "/World/Cam"
PIXEL_SAMPLES = 2
LIGHT_SAMPLES = 8
BSDF_SAMPLES = 8
MIN_DISTINCT = 3
SHOTS = 3
COUNTER = re.compile("^(\\d+) / (\\d+) samples( \\(paused\\))?( \u00b7 [0-9.]+ [GM]B)?$")

try:
    from PySide6.QtGui import QGuiApplication

    import guitest
    from guitest import FIXTURES, check, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.getParam("filename").setValue(os.path.join(FIXTURES, "scene-moonray-looks-sphere.usda"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    render.setPosition(0, 200)
    viewer.setPosition(0, 320)

    _held = []

    def options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, option_id):
        ids = options(param)
        if option_id not in ids:
            return False
        param.set(ids.index(option_id))
        return True

    def viewer_widget():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def overlay():
        w = viewer_widget()
        value = w.property("natronRefinementOverlay") if w is not None else None
        return str(value) if value else ""

    def counter():
        """(count, target) from the overlay, or None when there is no counter."""
        m = COUNTER.match(overlay())
        return (int(m.group(1)), int(m.group(2))) if m else None

    def picture_hash():
        """A hash of the viewer's pixels on screen, from a screen grab: a widget grab of the GL
        viewer can come out blank under llvmpipe. The top-left corner, where the counter is drawn,
        is left out."""
        w = viewer_widget()
        if w is None:
            return None
        top_left = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        margin = 240
        crop = image.copy(top_left.x() + margin, top_left.y(), max(w.width() - margin, 1), w.height())
        return hashlib.sha1(bytes(crop.constBits())).hexdigest()

    def steps():
        yield ("sleep", SETTLE_MS)
        section("setup")
        guitest.close_all_panels()
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        ok = yield ("until", lambda: CAMERA in options(settings.getParam("camera")), POLL_TIMEOUT_S)
        require(ok, "the settings' Camera menu lists %s" % CAMERA)
        require(choose(settings.getParam("camera"), CAMERA), "pick the camera")
        if not choose(settings.getParam("defaultRenderer"), MOONRAY_ID):
            check(True, "SKIP MoonRay is not available in this build (%r)" % (options(settings.getParam("defaultRenderer")),))
            return
        # The project format matches the render's: the viewer first fits the project format, and a
        # later refit to another size changes the mipmap level, so the same MoonRay engine would be
        # asked for a new size while its buffers still hold images of the old one.
        app.addFormat("moonrayRefine %dx%d" % SIZE)
        def pick_format(fmt):
            if fmt is None:
                return False
            ids = options(fmt)
            index = next((i for i, o in enumerate(ids) if "moonrayRefine" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if ("%dx%d" % SIZE) in o), None)
            if index is None:
                return False
            fmt.setValue(index)
            return True

        require(pick_format(app.getProjectParam("outputFormat")), "set the project format to %dx%d" % SIZE)
        pick_format(settings.getParam("NatronParamFormatChoice"))
        settings.getParam("NatronParamFormatSize").set(SIZE[0], SIZE[1])
        for name, value in (("moonrayPixelSamples", PIXEL_SAMPLES),
                            ("moonrayLightSamples", LIGHT_SAMPLES),
                            ("moonrayBSDFSamples", BSDF_SAMPLES)):
            knob = settings.getParam(name)
            require(knob is not None, "the MoonRay settings have a %s parameter" % name)
            knob.set(value)
        require(render.getParam("progressive") is not None, "USDRender has a progressive parameter")
        check(bool(render.getParam("progressive").get()), "Progressive starts on")

        section("refine")
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        ok = yield ("until", lambda: viewer_up(), STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")

        # Sampling stops at the first poll without a counter: the render has converged.
        images = []
        by_count = {}
        shots_taken = 0
        seen_counter = False
        counts = []
        began = time.monotonic()
        deadline = began + REFINE_TIMEOUT_S
        while time.monotonic() < deadline:
            c = counter()
            if c is not None:
                seen_counter = True
                if not counts or counts[-1] != c[0]:
                    counts.append(c[0])
                digest = picture_hash()
                if digest is not None and digest not in images:
                    images.append(digest)
                    # An image is filed under its count only if the counter held still across the
                    # grab, so a repaint between the two reads cannot put it under another count.
                    if counter() == c:
                        by_count.setdefault(c[0], set()).add(digest)
                    if shots_taken < SHOTS and len(images) > shots_taken:
                        shots_taken += 1
                        shot("usdrender-moonray-refine-step%d.png" % shots_taken)
            elif seen_counter:
                break
            yield ("sleep", SAMPLE_MS)
        if not seen_counter:
            shot("usdrender-moonray-refine-no-counter.png")
            report("NOTE viewer messages without a counter: %r" % (guitest.viewer_messages(),))
        require(seen_counter, "the viewer shows a samples counter (%r)" % (overlay(),))
        check(counter() is None, "the render converges and the counter disappears (%r)" % (overlay(),))
        # A count going down means the render began again, which a slow render does not.
        report("NOTE counts shown in order: %r, after %.0f s" % (counts, time.monotonic() - began))
        report("NOTE distinct images per sample count: %r" % (sorted((k, len(v)) for k, v in by_count.items()),))
        check(len(images) >= MIN_DISTINCT,
              "at least %d distinct images are displayed before convergence (%d)" % (MIN_DISTINCT, len(images)))
        check(any(len(v) >= 2 for v in by_count.values()),
              "at least two distinct images share a sample count (%r)" % (sorted((k, len(v)) for k, v in by_count.items()),))
        check(shots_taken >= 2, "screenshots of at least two distinct refinement steps were saved (%d)" % shots_taken)

    run(steps())
except Exception:
    try:
        from guitest import check as _check, finish as _finish
        _check(False, "setup error: " + traceback.format_exc())
        _finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
