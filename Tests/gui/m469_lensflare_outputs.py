"""M469 - LensFlare Layers And Diagram: every Output choice in the viewer.

Graph: LensFlare -> Grade -> Viewer.

Checks:
 1. The Output knob is labelled Output and offers the seven choices, Comp first.
 2. The Diagram Divisions and Diagram Size knobs exist, labelled by their script names.
 3. Each Output choice draws a lit area in the viewer at Fit zoom: pixels that differ from the same
    output graded to black, so the region of definition's outline and labels are the same in both.
 4. Ghost Aperture and Starburst Aperture are lit at the centre of their lit area.
 5. The Diagram draws a large area in the glass's blue.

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
GRADE_ID = "Grade"
LIT_PIXELS_MIN = 200
SPARSE_LIT_PIXELS_MIN = 8
SPARSE_OUTPUTS = ("comp", "flare", "starburst")
LIT_THRESHOLD = 30
GLASS_PIXELS_MIN = 2000
GLASS_BLUE_OVER_RED = 25
FALLBACK_STEP = 2
CENTRE_LIT_OUTPUTS = ("ghostAperture", "starburstAperture")
LIGHT_X = 1300.0
LIGHT_Y = 700.0
OUTPUTS = ("comp", "flare", "starburst", "ghost", "ghostAperture", "starburstAperture", "diagram")
DIAGRAM_KNOBS = ("diagramDivisions", "diagramSize")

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
        w = viewer_widget()
        if w is None:
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(origin.x(), origin.y(), w.width(), w.height()).convertToFormat(QImage.Format_RGBX8888)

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

    def lit_area(image, reference):
        """What image draws over reference: {"count", "glass", "centreLit"}, or None if either is missing.
        count is the pixels differing by more than LIT_THRESHOLD, glass those of them in the glass's blue,
        centreLit whether the centre of their bounding box is one of them."""
        if image is None or reference is None or image.size() != reference.size():
            return None
        width, height = image.width(), image.height()
        try:
            import numpy

            def pixels(img):
                data = numpy.frombuffer(bytes(img.constBits())[:img.sizeInBytes()], numpy.uint8)
                return data.reshape(height, img.bytesPerLine())[:, :width * 4].reshape(height, width, 4)[:, :, :3].astype(numpy.int16)

            a, b = pixels(image), pixels(reference)
            lit = numpy.abs(a - b).sum(axis=2) > LIT_THRESHOLD
            count = int(lit.sum())
            if count == 0:
                return {"count": 0, "glass": 0, "centreLit": False}
            glass = lit & (a[:, :, 2] - a[:, :, 0] >= GLASS_BLUE_OVER_RED) & (a[:, :, 2] >= a[:, :, 1])
            ys, xs = numpy.nonzero(lit)
            cy, cx = (int(ys.min()) + int(ys.max())) // 2, (int(xs.min()) + int(xs.max())) // 2
            return {"count": count, "glass": int(glass.sum()), "centreLit": bool(lit[cy, cx])}
        except ImportError:
            pass
        # Without numpy a pure-Python pass over every pixel takes seconds, so every other pixel
        # of every other row is read and each counts for four.
        da = bytes(image.constBits())[:image.sizeInBytes()]
        db = bytes(reference.constBits())[:reference.sizeInBytes()]
        stride = image.bytesPerLine()
        lit = set()
        glass = 0
        for y in range(0, height, FALLBACK_STEP):
            for x in range(0, width, FALLBACK_STEP):
                i = y * stride + 4 * x
                if abs(da[i] - db[i]) + abs(da[i + 1] - db[i + 1]) + abs(da[i + 2] - db[i + 2]) > LIT_THRESHOLD:
                    lit.add((x, y))
                    if da[i + 2] - da[i] >= GLASS_BLUE_OVER_RED and da[i + 2] >= da[i + 1]:
                        glass += 1
        if not lit:
            return {"count": 0, "glass": 0, "centreLit": False}
        xs = [p[0] for p in lit]
        ys = [p[1] for p in lit]
        cx = (min(xs) + max(xs)) // 2 // FALLBACK_STEP * FALLBACK_STEP
        cy = (min(ys) + max(ys)) // 2 // FALLBACK_STEP * FALLBACK_STEP
        weight = FALLBACK_STEP * FALLBACK_STEP
        return {"count": len(lit) * weight, "glass": glass * weight, "centreLit": (cx, cy) in lit}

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
        viewer.setPosition(0, 300)
        grade = app.createNode(GRADE_ID)
        require(grade is not None, "create Grade", gt.plugin_problem(GRADE_ID))
        _held.append(grade)
        grade.setPosition(0, 150)
        require(grade.connectInput(0, node), "connect the Grade to the LensFlare")
        require(viewer.connectInput(0, grade), "connect the Viewer to the Grade")
        gain = grade.getParam("multiply")
        require(gain is not None, "the Grade has a multiply parameter")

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

        for index, name in enumerate(OUTPUTS):
            output.setValue(index)
            gain.set(0.0, 0.0, 0.0, 1.0)
            yield from wait_rendered("Output = %s graded to black" % name)
            dark = grab_viewer()
            require(dark is not None, "grabbed the viewer with Output = %s graded to black" % name)
            gain.set(1.0, 1.0, 1.0, 1.0)
            yield from wait_rendered("Output = %s" % name)
            lit_min = SPARSE_LIT_PIXELS_MIN if name in SPARSE_OUTPUTS else LIT_PIXELS_MIN
            ok = yield ("until", lambda: (lit_area(grab_viewer(), dark) or {}).get("count", 0) >= lit_min, POLL_TIMEOUT_S)
            image = grab_viewer()
            area = lit_area(image, dark) or {"count": -1, "glass": -1, "centreLit": False}
            check(ok, "Output = %s draws a lit area (%d pixels differ from it graded to black, want %d)"
                  % (name, area["count"], lit_min))
            if name in CENTRE_LIT_OUTPUTS:
                check(area["centreLit"], "Output = %s is lit at the centre of its lit area" % name)
            if name == "diagram":
                check(area["glass"] >= GLASS_PIXELS_MIN, "the Diagram draws the glass in blue (%d pixels, want %d)"
                      % (area["glass"], GLASS_PIXELS_MIN))
            save_image(image, "m469_lensflare_output_%s" % name)

        output.setValue(0)
        grade.destroy()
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
