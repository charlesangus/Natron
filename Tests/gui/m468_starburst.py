"""M468 - LensFlare Starburst: the Starburst page and the starburst in the viewer.

Graph: LensFlare -> Viewer.

Checks:
 1. The Starburst page's knobs exist, and every label is the readable form of its script name.
 2. The default LensFlare draws a lit star at the centre of the frame.
 3. A light at the centre of the frame, ghosts off, viewer at 400% zoom (which zooms about the frame centre),
   draws a starburst at the default light and starburst intensity: a lit core
   with 6 spikes at 6 blades and 14 at 7 blades, counted on a ring around the core, and the two differ.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m468_starburst_defaults.png (full defaults: default light
and default starburst), m468_starburst_6_blades.png and m468_starburst_7_blades.png (viewer crops).

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m468-gui Tests/gui/run-gui-test.sh Tests/gui/m468_starburst.py <AppImage>
"""
import math
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
CHANGE_PICKUP_MS = 400
PLUGIN_ID = "LensFlare"
LIT_SAMPLES_MIN = 20
LIGHT_X = 960.0
LIGHT_Y = 540.0
STAR_ZOOM = "400%"
NO_GHOST_INDEX = 100
CORE_SUM_MIN = 600
CORE_SEARCH_RADIUS = 200
RING_RADIUS = 30
RING_SAMPLES = 720
SPIKE_LEVEL = 0.35
SPIKE_COUNTS = {6: (5, 7), 7: (12, 16)}
STARBURST_KNOBS = (
    "starburstScaleWithFStop", "starburstScale", "starburstIntensity", "starburstBlur", "starburstRotation",
    "starburstRotationWeight", "starburstVignetting", "starburstResolution", "starburstSamples",
    "starburstApertureSize", "starburstApertureBlades", "starburstApertureRoundness", "starburstApertureRotation",
    "starburstApertureSoftness", "starburstApertureGratingStrength", "starburstApertureScratchesStrength",
    "starburstApertureDustStrength", "starburstApertureImageStrength",
)

try:
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtGui import QGuiApplication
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
        w = viewer_widget()
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(origin.x(), origin.y(), w.width(), w.height())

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
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def lit_samples(image, step=4):
        count = 0
        for y in range(0, image.height(), step):
            for x in range(0, image.width(), step):
                c = image.pixelColor(x, y)
                if c.red() + c.green() + c.blue() > 60:
                    count += 1
        return count

    def differing_samples(a, b, step=4):
        if a is None or b is None or a.size() != b.size():
            return -1
        count = 0
        for y in range(0, a.height(), step):
            for x in range(0, a.width(), step):
                pa, pb = a.pixelColor(x, y), b.pixelColor(x, y)
                if abs(pa.red() - pb.red()) + abs(pa.green() - pb.green()) + abs(pa.blue() - pb.blue()) > 30:
                    count += 1
        return count

    def readable(script_name):
        spaced = re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])", " ", script_name[0].upper() + script_name[1:])
        return spaced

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

    def pixel_sum(image, x, y):
        c = image.pixelColor(x, y)
        return c.red() + c.green() + c.blue()

    def find_core(image):
        """The centre of the saturated core near where the light is expected, or None."""
        if image is None:
            return None
        cx = image.width() // 2
        cy = image.height() // 2
        xs, ys = [], []
        for y in range(max(cy - CORE_SEARCH_RADIUS, 0), min(cy + CORE_SEARCH_RADIUS, image.height())):
            for x in range(max(cx - CORE_SEARCH_RADIUS, 0), min(cx + CORE_SEARCH_RADIUS, image.width())):
                if pixel_sum(image, x, y) >= CORE_SUM_MIN:
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return (sum(xs) / len(xs), sum(ys) / len(ys))

    def count_spikes(image, core):
        """The number of separate bright arcs on the ring of RING_RADIUS pixels around core."""
        profile = []
        for i in range(RING_SAMPLES):
            a = 2.0 * math.pi * i / RING_SAMPLES
            x = int(round(core[0] + RING_RADIUS * math.cos(a)))
            y = int(round(core[1] + RING_RADIUS * math.sin(a)))
            if 0 <= x < image.width() and 0 <= y < image.height():
                profile.append(pixel_sum(image, x, y))
            else:
                profile.append(0)
        peak = max(profile)
        if peak <= 0:
            return 0
        lit = [v >= SPIKE_LEVEL * peak for v in profile]
        return sum(1 for i in range(RING_SAMPLES) if lit[i] and not lit[i - 1])

    def steps():
        gt.section("starburst")
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        gt.close_all_panels()

        node = app.createNode(PLUGIN_ID)
        require(node is not None, "create LensFlare", gt.plugin_problem(PLUGIN_ID))
        _held.append(node)
        node.setPosition(0, 0)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        _held.append(viewer)
        viewer.setPosition(0, 150)
        require(viewer.connectInput(0, node), "connect the Viewer to the LensFlare")

        for name, value in (("wavelengths", 3), ("minDivisions", 4), ("maxDivisions", 8)):
            p = node.getParam(name)
            require(p is not None, "LensFlare has a %s parameter" % name)
            p.setValue(value)

        for name in STARBURST_KNOBS:
            p = node.getParam(name)
            check(p is not None, "the Starburst page has a %s knob" % name)
            if p is not None:
                check(p.getLabel() == readable(name),
                      "%s is labelled by its script name (got %r)" % (name, p.getLabel()))

        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")

        set_zoom("100%")
        yield from wait_rendered("the default LensFlare")
        defaults = grab_viewer()
        check(defaults is not None and lit_samples(defaults) >= LIT_SAMPLES_MIN,
              "the default LensFlare draws a lit star at the centre of the frame")
        save_image(defaults, "m468_starburst_defaults")

        light = node.getParam("light1Position")
        require(light is not None, "the first light's Position knob exists")
        light.setValue(LIGHT_X, 0)
        light.setValue(LIGHT_Y, 1)

        for name, value in (("isolateGhost", True), ("ghost", NO_GHOST_INDEX), ("starburstSamples", 4)):
            p = node.getParam(name)
            require(p is not None, "LensFlare has a %s parameter" % name)
            p.setValue(value)
        set_zoom(STAR_ZOOM)

        shots = []
        for blades in (6, 7):
            p = node.getParam("starburstApertureBlades")
            require(p is not None, "the Starburst Aperture Blades knob exists")
            p.setValue(blades)
            yield from wait_rendered("%d blades" % blades)
            ok = yield ("until", lambda: find_core(grab_viewer()) is not None, POLL_TIMEOUT_S)
            image = grab_viewer()
            core = find_core(image)
            check(ok and core is not None, "the viewer draws a lit core for the highlight at %d blades" % blades)
            save_image(image, "m468_starburst_%d_blades" % blades)
            shots.append(image)
            if core is not None:
                spikes = count_spikes(image, core)
                low, high = SPIKE_COUNTS[blades]
                check(low <= spikes <= high, "%d blades draw %d to %d spikes around the core (counted %d)" % (blades, low, high, spikes))
        diff = differing_samples(shots[0], shots[1])
        check(diff >= LIT_SAMPLES_MIN, "6 and 7 blades draw different starbursts (%d differing samples)" % diff)

        node.destroy()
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
