"""M468 - LensFlare Starburst: the Starburst page and the starburst in the viewer.

Graph: LensFlare -> Viewer.

Checks:
 1. The Starburst page's knobs exist, and every label is the readable form of its script name.
 2. With the starburst on, the viewer draws a lit flare for 6 and for 7 blades, and the two differ.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m468_starburst_6_blades.png and
m468_starburst_7_blades.png (viewer crops).

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m468-gui Tests/gui/run-gui-test.sh Tests/gui/m468_starburst.py <AppImage>
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 2500
PLUGIN_ID = "LensFlare"
LIT_SAMPLES_MIN = 20
STARBURST_KNOBS = (
    "starburstScaleWithFStop", "starburstScale", "starburstIntensity", "starburstBlur", "starburstRotation",
    "starburstRotationWeight", "starburstVignetting", "starburstResolution", "starburstSamples",
    "starburstApertureSize", "starburstApertureBlades", "starburstApertureRoundness", "starburstApertureRotation",
    "starburstApertureSoftness", "starburstApertureGratingStrength", "starburstApertureScratchesStrength",
    "starburstApertureDustStrength", "starburstApertureImageStrength",
)

try:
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
        return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", " ", script_name[0].upper() + script_name[1:])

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

        light = node.getParam("light1Position")
        require(light is not None, "the first light's Position knob exists")
        light.setValue(960.0, 0)
        light.setValue(540.0, 1)

        for name in STARBURST_KNOBS:
            p = node.getParam(name)
            check(p is not None, "the Starburst page has a %s knob" % name)
            if p is not None:
                check(p.getLabel() == readable(name),
                      "%s is labelled by its script name (got %r)" % (name, p.getLabel()))

        for name, value in (("starburstIntensity", 1.0), ("starburstResolution", 0), ("starburstSamples", 4)):
            p = node.getParam(name)
            if p is not None:
                p.setValue(value)

        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")

        shots = []
        for blades in (6, 7):
            p = node.getParam("starburstApertureBlades")
            require(p is not None, "the Starburst Aperture Blades knob exists")
            p.setValue(blades)
            yield ("sleep", SETTLE_MS)
            image = grab_viewer()
            check(image is not None and lit_samples(image) > LIT_SAMPLES_MIN, "the viewer draws a lit flare at %d blades" % blades)
            save_image(image, "m468_starburst_%d_blades" % blades)
            shots.append(image)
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
