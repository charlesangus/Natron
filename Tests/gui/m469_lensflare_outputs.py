"""M469 - LensFlare Layers And Diagram: every Output choice in the viewer.

Graph: LensFlare -> Viewer.

Checks:
 1. The Output knob is labelled Output and offers the seven choices, Comp first.
 2. The Diagram Divisions and Diagram Size knobs exist, labelled by their script names.
 3. Each Output choice renders a lit image in the viewer at Fit zoom, and the Diagram differs from the Comp.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m469_lensflare_output_<choice>.png for comp, flare,
starburst, ghost, ghostAperture, starburstAperture and diagram.

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m469-gui Tests/gui/run-gui-test.sh Tests/gui/m469_lensflare_outputs.py <AppImage>
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 60.0
CHANGE_PICKUP_MS = 400
PLUGIN_ID = "LensFlare"
LIT_SAMPLES_MIN = 8
LIGHT_X = 1300.0
LIGHT_Y = 700.0
OUTPUTS = ("comp", "flare", "starburst", "ghost", "ghostAperture", "starburstAperture", "diagram")
DIAGRAM_KNOBS = ("diagramDivisions", "diagramSize")

try:
    from PySide6.QtGui import QGuiApplication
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

    def differing_samples(a, b, step=1, threshold=30):
        if a is None or b is None or a.size() != b.size():
            return -1
        count = 0
        for y in range(0, a.height(), step):
            for x in range(0, a.width(), step):
                pa, pb = a.pixelColor(x, y), b.pixelColor(x, y)
                if abs(pa.red() - pb.red()) + abs(pa.green() - pb.green()) + abs(pa.blue() - pb.blue()) > threshold:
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

    def steps():
        gt.section("outputs")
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
        light.set(LIGHT_X, LIGHT_Y)

        output = node.getParam("output")
        require(output is not None, "LensFlare has an output parameter")
        check(output.getLabel() == "Output", "the output knob is labelled Output (got %r)" % output.getLabel())
        check(output.getNumOptions() == len(OUTPUTS),
              "Output offers %d choices (got %d: %r)" % (len(OUTPUTS), output.getNumOptions(), list(output.getOptions())))
        check(output.getValue() == 0, "Output defaults to its first choice, Comp")
        for name in DIAGRAM_KNOBS:
            p = node.getParam(name)
            check(p is not None, "the Raytracing page has a %s knob" % name)
            if p is not None:
                check(p.getLabel() == readable(name), "%s is labelled by its script name (got %r)" % (name, p.getLabel()))

        ok = yield ("until", gt.viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is up")
        set_zoom("Fit")

        # A flare is mostly black with a few small features, and the viewer's frame
        # and labels are lit even with nothing rendered, so "lit" means differing
        # from the viewer showing the disabled (empty) node, compared pixel by pixel.
        disable = node.getParam("disableNode")
        require(disable is not None, "LensFlare has a disableNode parameter")
        disable.setValue(True)
        yield from wait_rendered("the disabled LensFlare")
        blank = grab_viewer()
        require(blank is not None, "grabbed the blank viewer")
        disable.setValue(False)

        shots = {}
        for index, name in enumerate(OUTPUTS):
            output.setValue(index)
            yield from wait_rendered("Output = %s" % name)
            ok = yield ("until", lambda: differing_samples(grab_viewer(), blank) >= LIT_SAMPLES_MIN, POLL_TIMEOUT_S)
            image = grab_viewer()
            check(ok, "Output = %s draws a lit image (%d samples differ from the blank viewer)"
                  % (name, differing_samples(image, blank)))
            save_image(image, "m469_lensflare_output_%s" % name)
            shots[name] = image
        diff = differing_samples(shots.get("comp"), shots.get("diagram"), step=4)
        check(diff >= LIT_SAMPLES_MIN, "the Diagram differs from the Comp (%d differing samples)" % diff)

        output.setValue(0)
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
