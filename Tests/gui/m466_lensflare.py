"""M466 - LensFlare Ghost Tracing: a LensFlare with a second light, shown in the viewer.

Graph: LensFlare -> Viewer.

Checks:
 1. Add Light creates a second light whose Enabled, Position, Intensity, Illuminant and Tint knobs
    and Remove Light button exist, and the Lights list reads "1 2".
 2. Both lights' positions are set through their knobs (viewer handle dragging is not scripted: a
    handle drag depends on the viewer's pixel-to-canvas mapping, which this script does not
    reproduce). The viewer draws a lit flare afterwards and it differs from the one with one light.
 3. The panel fits 1920x1080: it is no taller than the screen and no scroll area in it needs a
    horizontal scroll bar.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m466_lensflare_one_light.png,
m466_lensflare_two_lights.png (viewer crops) and m466_lensflare_panel.png (properties panel).

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m466-gui Tests/gui/run-gui-test.sh Tests/gui/m466_lensflare.py <AppImage>
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 1500
SCREEN_WIDTH = 1920
SCREEN_HEIGHT = 1080
PLUGIN_ID = "LensFlare"
LIGHT_SUFFIXES = ("Enabled", "Position", "Intensity", "Illuminant", "Tint")
CHANGED_SAMPLES_MIN = 20

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QAbstractScrollArea, QApplication, QLabel, QLineEdit

    import guitest as gt
    from guitest import check, report, require

    _held = []

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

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

    def steps():
        gt.section("lensflare")
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = graph_view()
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

        # A modest trace keeps the render quick under llvmpipe.
        for name, value in (("wavelengths", 3), ("minDivisions", 4), ("maxDivisions", 16)):
            p = node.getParam(name)
            require(p is not None, "LensFlare has a %s parameter" % name)
            p.setValue(value)

        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open LensFlare's settings panel")
        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        yield ("sleep", SETTLE_MS)

        light1_pos = node.getParam("light1Position")
        require(light1_pos is not None, "the first light's Position knob exists")
        require(node.getParam("light2Position") is None, "there is no second light yet")
        light1_pos.setValue(900.0, 0)
        light1_pos.setValue(700.0, 1)
        yield ("sleep", SETTLE_MS)
        one_light = grab_viewer()
        check(one_light is not None and lit_samples(one_light) > CHANGED_SAMPLES_MIN, "the viewer draws a lit flare for one light")
        save_image(one_light, "m466_lensflare_one_light")

        add = node.getParam("addLight")
        require(add is not None, "LensFlare has an Add Light button")
        add.trigger()
        yield ("sleep", SETTLE_MS)
        for suffix in LIGHT_SUFFIXES:
            check(node.getParam("light2" + suffix) is not None, "the second light has its %s knob" % suffix)
        check(node.getParam("removeLight2") is not None, "the second light has a Remove Light button")
        lights = node.getParam("lights")
        check(lights is not None and lights.getValue().split() == ["1", "2"], "the Lights list reads 1 2 (got %r)" % (lights.getValue() if lights else None))

        light2_pos = node.getParam("light2Position")
        if light2_pos is not None:
            light1_pos.setValue(1100.0, 0)
            light1_pos.setValue(300.0, 1)
            light2_pos.setValue(500.0, 0)
            light2_pos.setValue(800.0, 1)
        yield ("sleep", SETTLE_MS * 2)
        two_lights = grab_viewer()
        diff = differing_samples(one_light, two_lights)
        check(two_lights is not None and lit_samples(two_lights) > CHANGED_SAMPLES_MIN, "the viewer draws a lit flare for two lights")
        check(diff >= CHANGED_SAMPLES_MIN, "moving the first light and adding a second changes the viewer (%d differing samples)" % diff)
        save_image(two_lights, "m466_lensflare_two_lights")

        panel = panel_of(node)
        require(panel is not None, "LensFlare's panel is still open")
        report("NOTE LensFlare panel: width %d, height %d, screen %dx%d" % (panel.width(), panel.height(), SCREEN_WIDTH, SCREEN_HEIGHT))
        check(panel.height() <= SCREEN_HEIGHT, "the panel (%d px) fits the %d px screen" % (panel.height(), SCREEN_HEIGHT))
        check(panel.width() <= SCREEN_WIDTH, "the panel (%d px) fits the %d px screen width" % (panel.width(), SCREEN_WIDTH))
        wide = []
        for area in panel.findChildren(QAbstractScrollArea):
            try:
                bar = area.horizontalScrollBar()
                if area.isVisible() and bar.isVisible() and bar.maximum() > 0:
                    wide.append(area.objectName() or "scroll area")
            except RuntimeError:
                continue
        check(not wide, "no scroll area in the panel scrolls horizontally (%s)" % ", ".join(wide))
        gt.shot("m466_lensflare_panel.png")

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
