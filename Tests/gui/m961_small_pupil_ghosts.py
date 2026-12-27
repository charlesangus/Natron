"""M961 - LensFlare Ghosts For Small-Pupil Lenses: database lenses with a small entrance pupil draw ghosts.

Graph: LensFlare -> Grade -> Viewer. The LensFlare keeps its default settings except for the lens and
the first light's position, which is where the lens browser's Flare preview puts its light when it
has no node to copy: (0.72, 0.68) of the project format from its bottom left.

For each lens below, in turn:
 1. Output = Comp at Grade gain 1: the viewer at Fit zoom is saved as m961_<lens>.png.
 2. Output = Flare (the ghosts alone, so no light core or starburst) is grabbed graded to black and
    at GHOST_GAIN; the exposed grab is saved as m961_<lens>_flare.png and the pixels differing from
    the black one are counted.
Checks, one per lens: "<lens> shows ghost pixels" (at least GHOST_PIXELS_MIN differ). The default lens,
Nikon AF Zoom-Nikkor 28-85mm, only has to render. A failed lens check never stops the run, so an
older build still writes every image for a before/after comparison.

When natron.log says GPU compute is ready and LensFlare has an Execution knob, every lens is run
again forced to GPU, with _gpu before the suffix of each file and " (GPU)" after each check; the CPU
pass forces CPU in that case.

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m961_<lens>.png and m961_<lens>_flare.png for
canon_ef8_15, kinoptik_super_tegea_1_9mm, kinoptik_tegea_5_7mm, nikon_fisheye_6mm_f2_8,
nikon_fisheye_6mm_f5_6, olympus_om_zuiko_8mm, sigma_8mm_f3_5 and nikon_28_85mm.

Run through Tests/gui/run-gui-test.sh at 1920x1080 (eight default-quality renders, so give it
GUI_TEST_TIMEOUT=900 locally, as the remote --gui jobs do):
    NATRON_GUI_TEST_OUT=build/m961-gui GUI_TEST_TIMEOUT=900 Tests/gui/run-gui-test.sh Tests/gui/m961_small_pupil_ghosts.py <AppImage>
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 50.0
CHANGE_PICKUP_MS = 400
PLUGIN_ID = "LensFlare"
GRADE_ID = "Grade"
LIGHT_U = 0.72
LIGHT_V = 0.68
FALLBACK_FORMAT = (1920.0, 1080.0)
# A light of Intensity 1 gives ghosts about a thousandth of its own value, too dark to count in an
# 8-bit screen grab at gain 1.
GHOST_GAIN = 64.0
GHOST_PIXELS_MIN = 50
LIT_THRESHOLD = 30
FALLBACK_STEP = 2
OUTPUT_COMP = 0
OUTPUT_FLARE = 1
EXECUTION = {"cpu": 1, "gpu": 2}
GPU_READY_LINE = "GPU compute ready on"
GPU_UNAVAILABLE_LINE = "GPU compute is unavailable:"
REFERENCE_LENS = "nikon_28_85mm"
LENSES = (
    ("canon_ef8_15", "Canon/Canon EF8-15mm f4L Fisheye USM"),
    ("kinoptik_super_tegea_1_9mm", "Kinoptic/Kinoptik Super-Tegea 1.9mm f1.9 Fisheye"),
    ("kinoptik_tegea_5_7mm", "Kinoptic/Kinoptik Tegea 5.7mm f1.8"),
    ("nikon_fisheye_6mm_f2_8", "Nikon/Nikon Fisheye-Nikkor 6mm f2.8"),
    ("nikon_fisheye_6mm_f5_6", "Nikon/Nikon Fisheye-Nikkor 6mm f5.6"),
    ("olympus_om_zuiko_8mm", "Olympus/Olympus OM Zuiko 8mm f2.8 Circular Fisheye"),
    ("sigma_8mm_f3_5", "Sigma/Sigma 8mm F3.5 EX DG Circular Fisheye"),
    (REFERENCE_LENS, "Nikon/Nikon AF Zoom-Nikkor 28-85mm f3.5-4.5"),
)

try:
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtWidgets import QApplication

    import NatronEngine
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

    def wait_rendered():
        """Yields until the viewer has rendered and stayed rendered; returns whether it did in time."""
        yield ("sleep", CHANGE_PICKUP_MS)
        ok = yield ("until", viewer_rendered, RENDER_TIMEOUT_S)
        if not ok:
            return False
        yield ("sleep", CHANGE_PICKUP_MS)
        ok = yield ("until", viewer_rendered, RENDER_TIMEOUT_S)
        return bool(ok)

    def save_image(image, name):
        path = os.path.join(gt.OUT, name + ".png")
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def lit_count(image, reference):
        """The pixels of image differing from reference by more than LIT_THRESHOLD, or -1 if either is missing."""
        if image is None or reference is None or image.size() != reference.size():
            return -1
        width, height = image.width(), image.height()
        try:
            import numpy

            def pixels(img):
                data = numpy.frombuffer(bytes(img.constBits())[:img.sizeInBytes()], numpy.uint8)
                return data.reshape(height, img.bytesPerLine())[:, :width * 4].reshape(height, width, 4)[:, :, :3].astype(numpy.int16)

            return int((numpy.abs(pixels(image) - pixels(reference)).sum(axis=2) > LIT_THRESHOLD).sum())
        except ImportError:
            pass
        # Without numpy a pure-Python pass over every pixel takes seconds, so every other pixel
        # of every other row is read and each counts for four.
        da = bytes(image.constBits())[:image.sizeInBytes()]
        db = bytes(reference.constBits())[:reference.sizeInBytes()]
        stride = image.bytesPerLine()
        count = 0
        for y in range(0, height, FALLBACK_STEP):
            for x in range(0, width, FALLBACK_STEP):
                i = y * stride + 4 * x
                if abs(da[i] - db[i]) + abs(da[i + 1] - db[i + 1]) + abs(da[i + 2] - db[i + 2]) > LIT_THRESHOLD:
                    count += 1
        return count * FALLBACK_STEP * FALLBACK_STEP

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

    def project_format():
        """(width, height) of the project's output format, read from its menu entry."""
        fmt = app.getProjectParam("outputFormat")
        if fmt is not None:
            label = str(fmt.getOption(fmt.getValue()))
            m = re.search(r"(\d+)\s*x\s*(\d+)", label)
            if m:
                return float(m.group(1)), float(m.group(2))
            report("NOTE could not read a size from the project format %r" % label)
        return FALLBACK_FORMAT

    def gpu_log_line():
        path = os.path.join(gt.OUT, "natron.log")
        if not os.path.isfile(path):
            return None
        with open(path, errors="replace") as f:
            for line in f:
                if GPU_READY_LINE in line or GPU_UNAVAILABLE_LINE in line:
                    return line.strip()
        return None

    def gpu_expected():
        """(whether GPU compute can use a device, why), from NATRON_GPU, the compute preference and natron.log."""
        if os.environ.get("NATRON_GPU", "").strip().lower() == "off":
            return False, "NATRON_GPU=off"
        mode = NatronEngine.natron.getSettings().getParam("GPUComputeMode")
        label = mode.getOption(mode.get()).lower() if mode is not None else ""
        if "off" in label:
            return False, "the GPU compute preference is %r" % label
        line = gpu_log_line()
        if line is None:
            return False, "natron.log says neither %r nor %r" % (GPU_READY_LINE, GPU_UNAVAILABLE_LINE)
        return GPU_READY_LINE in line, line

    def run_lens(node, lens, output, gain, short, lens_id, device):
        suffix = "_gpu" if device == "gpu" else ""
        tag = " (GPU)" if device == "gpu" else ""
        started = time.time()
        output.setValue(OUTPUT_COMP)
        gain.set(1.0, 1.0, 1.0, 1.0)
        lens.set(lens_id)
        if lens.get() != lens_id:
            report("NOTE the lens knob holds %r after setting %r" % (lens.get(), lens_id))
        rendered = yield from wait_rendered()
        comp = grab_viewer()
        save_image(comp, "m961_%s%s" % (short, suffix))
        error = gt.node_error(node)
        if error:
            report("NOTE %s%s: LensFlare reports %r" % (lens_id, tag, error))

        if short == REFERENCE_LENS:
            check(rendered and comp is not None and not error, "%s renders%s" % (lens_id, tag))
            report("NOTE %s%s took %.1f s" % (lens_id, tag, time.time() - started))
            return

        output.setValue(OUTPUT_FLARE)
        gain.set(0.0, 0.0, 0.0, 1.0)
        dark_ok = yield from wait_rendered()
        dark = grab_viewer()
        gain.set(GHOST_GAIN, GHOST_GAIN, GHOST_GAIN, 1.0)
        lit_ok = yield from wait_rendered()
        flare = grab_viewer()
        save_image(flare, "m961_%s%s_flare" % (short, suffix))
        count = lit_count(flare, dark)
        if not (rendered and dark_ok and lit_ok):
            report("NOTE %s%s: the viewer was still rendering after %d s" % (lens_id, tag, int(RENDER_TIMEOUT_S)))
        check(count >= GHOST_PIXELS_MIN, "%s shows ghost pixels%s (%d pixels of Output = Flare at gain %g differ from it "
              "graded to black, want %d)" % (lens_id, tag, count, GHOST_GAIN, GHOST_PIXELS_MIN))
        report("NOTE %s%s took %.1f s" % (lens_id, tag, time.time() - started))

    def steps():
        gt.section("ghosts")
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

        model = node.getParam("lensModel")
        lens = node.getParam("lens")
        output = node.getParam("output")
        light = node.getParam("light1Position")
        require(model is not None and lens is not None, "LensFlare has the lensModel and lens knobs")
        require(output is not None, "LensFlare has an output parameter")
        require(light is not None, "the first light's Position knob exists")
        model.set("Database")
        width, height = project_format()
        light.set(LIGHT_U * width, LIGHT_V * height)
        report("NOTE format %gx%g, light at (%g, %g)" % (width, height, LIGHT_U * width, LIGHT_V * height))

        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        set_zoom("Fit")

        execution = node.getParam("execution")
        use_gpu, why = gpu_expected()
        report("NOTE GPU pass: %s (%s)" % ("yes" if use_gpu and execution is not None else "no",
                                          why if execution is not None else "LensFlare has no execution knob"))
        devices = ["cpu", "gpu"] if use_gpu and execution is not None else ["cpu"]
        for device in devices:
            if execution is not None and len(devices) > 1:
                execution.setValue(EXECUTION[device])
            for short, lens_id in LENSES:
                yield from run_lens(node, lens, output, gain, short, lens_id, device)

        output.setValue(OUTPUT_COMP)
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
