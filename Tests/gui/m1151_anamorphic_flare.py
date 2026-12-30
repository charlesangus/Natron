"""M1151 - LensFlare Biconic Surfaces: an anamorphic lens draws stretched ghosts, on the CPU and the GPU.

Graph: LensFlare -> Grade -> Viewer. The lens is picked from the lens browser opened by the node's
Browse button, with the browser's Anamorphic filter set to Yes.

Browser checks: the filtered list is not empty and contains LENS_ID; the grid draws archive
thumbnails and LENS_ID's cell is not a flat colour; picking the lens and pressing OK sets the node's
lens knob. The grid is saved as m1151_browser.png.

Render checks, per device: with the light off-axis and Output = Flare, the frame graded to black is
the no-light reference. The frame at GHOST_GAIN, less that reference, is split into connected regions
of lit pixels. At least one region of GHOST_REGION_MIN pixels or more must have a bounding box aspect
(width / height) outside [ASPECT_ROUND_MIN, ASPECT_ROUND_MAX], which a spherical lens's round ghosts
never leave. The first pass forces the CPU when GPU compute is ready, and a second pass forces the GPU.

Streak checks, on the CPU: with Isolate Ghost on and Light Size 0, Ghost steps up from 0 to
STREAK_SCAN_LAST until a lit region is a line at least STREAK_LINE_WIDTH_MIN pixels wide and
at most STREAK_LINE_HEIGHT_MAX high: a ghost bouncing within the front cylinders that images a point
light to a line. At Light Size STREAK_LIGHT_SIZE degrees that ghost's largest region must be a
horizontal streak: aspect above STREAK_ASPECT_MIN, height above STREAK_HEIGHT_MIN pixels and taller
than the point light's line. The frame is saved as m1151_streak.png.

GPU checks, only when natron.log says GPU compute is ready and LensFlare has an Execution knob: the
GPU frame has stretched ghosts too, and its mean absolute difference from the CPU frame is at most
GPU_MEAN_ERROR_MAX (0-255 per channel).

Screenshots (one file each, in $NATRON_GUI_TEST_OUT): m1151_browser.png, m1151_flare_cpu.png,
m1151_streak.png and, when the GPU pass runs, m1151_flare_gpu.png.

Run through Tests/gui/run-gui-test.sh at 1920x1080:
    NATRON_GUI_TEST_OUT=build/m1151-gui GUI_TEST_TIMEOUT=600 Tests/gui/run-gui-test.sh Tests/gui/m1151_anamorphic_flare.py <AppImage>
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 60.0
CHANGE_PICKUP_MS = 400
SETTLE_MS = 700
PLUGIN_ID = "LensFlare"
GRADE_ID = "Grade"
LENS_ID = "Panavision/c50-50mm-t2.3"
LIGHT_U = 0.72
LIGHT_V = 0.68
FALLBACK_FORMAT = (1920.0, 1080.0)
# A light of Intensity 1 gives ghosts about a thousandth of its own value, too dark to see in an
# 8-bit screen grab at gain 1.
GHOST_GAIN = 64.0
LIT_THRESHOLD = 30
GHOST_REGION_MIN = 150
ASPECT_ROUND_MIN = 0.85
ASPECT_ROUND_MAX = 1.18
GPU_MEAN_ERROR_MAX = 6.0
# Drawn at half of a 1920x1080 format, about the viewer's size at Fit, the first such ghost is ghost 20,
# a 42x1 px line at Light Size 0 and a 42x7 px streak at 0.2 degrees. Shorter lines come first in the
# scan, and their streaks at 0.2 degrees are too short to read as horizontal.
STREAK_SCAN_LAST = 60
STREAK_LINE_WIDTH_MIN = 32
STREAK_LINE_HEIGHT_MAX = 4
STREAK_LIGHT_SIZE = 0.2
STREAK_ASPECT_MIN = 4.0
STREAK_HEIGHT_MIN = 2
FLAT_STDDEV_MIN = 4.0
OUTPUT_FLARE = 1
EXECUTION = {"cpu": 1, "gpu": 2}
GPU_READY_LINE = "GPU compute ready on"
GPU_UNAVAILABLE_LINE = "GPU compute is unavailable:"

try:
    from PySide6.QtGui import QGuiApplication, QImage
    from PySide6.QtCore import Q_ARG, QMetaObject, Qt
    from PySide6.QtWidgets import QApplication, QComboBox, QDialogButtonBox, QListView, QTableView, QToolButton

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

    def browser():
        shown = [w for w in gt.widgets_of("LensBrowser") if w.isVisible()]
        return shown[0] if shown else None

    def child(dialog, kind, name):
        found = dialog.findChild(kind, name)
        require(found is not None, "the browser has its %s widget" % name)
        return found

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

    def rgbx_rows(image):
        """The rows of image, a Format_RGBX8888 QImage, as bytes of four values per pixel."""
        width, height, stride = image.width(), image.height(), image.bytesPerLine()
        data = bytes(image.constBits())[:image.sizeInBytes()]
        return [data[y * stride:y * stride + width * 4] for y in range(height)]

    def channel_values(row):
        """The R, G and B values of an RGBX row, the padding byte left out."""
        return row[0::4] + row[1::4] + row[2::4]

    def lit_mask(image, reference):
        """Rows of booleans: the pixels of image differing from reference by more than LIT_THRESHOLD, or None."""
        if image is None or reference is None or image.size() != reference.size():
            return None
        mask = []
        for a, b in zip(rgbx_rows(image), rgbx_rows(reference)):
            mask.append([abs(a[i] - b[i]) + abs(a[i + 1] - b[i + 1]) + abs(a[i + 2] - b[i + 2]) > LIT_THRESHOLD
                         for i in range(0, len(a), 4)])
        return mask

    def regions(mask):
        """(pixel count, width, height) of each 8-connected region of True pixels in mask."""
        height = len(mask)
        width = len(mask[0]) if height else 0
        seen = [list(row) for row in mask]
        found = []
        for y0, x0 in [(y, x) for y in range(height) for x in range(width) if seen[y][x]]:
            if not seen[y0][x0]:
                continue
            seen[y0][x0] = False
            stack = [(y0, x0)]
            count = 0
            x_lo = x_hi = x0
            y_lo = y_hi = y0
            while stack:
                y, x = stack.pop()
                count += 1
                x_lo, x_hi = min(x_lo, x), max(x_hi, x)
                y_lo, y_hi = min(y_lo, y), max(y_hi, y)
                for ny in range(max(0, y - 1), min(height, y + 2)):
                    for nx in range(max(0, x - 1), min(width, x + 2)):
                        if seen[ny][nx]:
                            seen[ny][nx] = False
                            stack.append((ny, nx))
            found.append((count, x_hi - x_lo + 1, y_hi - y_lo + 1))
        return found

    def mean_abs_error(a, b):
        if a is None or b is None or a.size() != b.size():
            return None
        total = 0
        count = 0
        for row_a, row_b in zip(rgbx_rows(a), rgbx_rows(b)):
            values_a, values_b = channel_values(row_a), channel_values(row_b)
            total += sum(abs(x - y) for x, y in zip(values_a, values_b))
            count += len(values_a)
        return total / float(count) if count else 0.0

    def stddev(image):
        """The standard deviation of every channel value of image."""
        values = b"".join(channel_values(row) for row in rgbx_rows(image))
        if not values:
            return 0.0
        mean = sum(values) / float(len(values))
        return (sum((v - mean) ** 2 for v in values) / float(len(values))) ** 0.5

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

    def row_of(model, lens_id):
        for row in range(model.rowCount()):
            if model.index(row, 0).data(Qt.UserRole) == lens_id:
                return row
        return -1

    def pick_from_browser(node, browse, lens):
        gt.section("browser")
        browse.trigger()
        ok = yield ("until", lambda: browser() is not None, POLL_TIMEOUT_S)
        require(ok, "the lens browser opens from the Browse button")
        dialog = browser()
        table = child(dialog, QTableView, "lensTable")
        grid = child(dialog, QListView, "lensGrid")
        anamorphic = child(dialog, QComboBox, "anamorphicFilter")
        index = anamorphic.findText("Yes")
        require(index >= 0, "the Anamorphic filter offers Yes")
        anamorphic.setCurrentIndex(index)
        QApplication.processEvents()

        rows = table.model().rowCount()
        check(rows > 0, "the Anamorphic = Yes list is not empty: %d lenses" % rows)
        row = row_of(table.model(), LENS_ID)
        require(row >= 0, "the Anamorphic = Yes list shows %s" % LENS_ID)

        child(dialog, QToolButton, "lensViewGrid").click()
        QApplication.processEvents()
        check(grid.isVisible(), "the Grid button shows the thumbnail grid")
        check(bool(grid.property("thumbnailsFromArchive")), "the grid shows archive thumbnails, not cross-section diagrams")
        grid_row = row_of(grid.model(), LENS_ID)
        require(grid_row >= 0, "the grid shows %s" % LENS_ID)
        cell = grid.model().index(grid_row, 0)
        grid.scrollTo(cell)
        grid.setCurrentIndex(cell)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        QApplication.processEvents()
        rect = grid.visualRect(cell)
        cell_image = grid.viewport().grab(rect).toImage().convertToFormat(QImage.Format_RGBX8888)
        spread = stddev(cell_image)
        check(spread >= FLAT_STDDEV_MIN, "the %s thumbnail is not a flat placeholder (pixel stddev %.1f, want %.1f)"
              % (LENS_ID, spread, FLAT_STDDEV_MIN))
        gt.shot("m1151_browser.png")

        check(dialog.property("selectedLensId") == LENS_ID, "selecting the grid cell selects %s" % LENS_ID)
        buttons = dialog.findChild(QDialogButtonBox)
        require(buttons is not None, "the browser has its OK and Cancel buttons")
        buttons.button(QDialogButtonBox.Ok).click()
        ok = yield ("until", lambda: browser() is None, POLL_TIMEOUT_S)
        check(ok, "the browser closes on OK")
        check(lens.get() == LENS_ID, "OK sets the lens knob to %s (it holds %r)" % (LENS_ID, lens.get()))

    def render_device(node, output, gain, device):
        """Renders the ghosts alone with and without gain; returns (lit frame, region list or None)."""
        tag = " (GPU)" if device == "gpu" else ""
        output.setValue(OUTPUT_FLARE)
        gain.set(0.0, 0.0, 0.0, 1.0)
        dark_ok = yield from wait_rendered()
        dark = grab_viewer()
        gain.set(GHOST_GAIN, GHOST_GAIN, GHOST_GAIN, 1.0)
        lit_ok = yield from wait_rendered()
        lit = grab_viewer()
        save_image(lit, "m1151_flare_" + device)
        error = gt.node_error(node)
        if error:
            report("NOTE LensFlare%s reports %r" % (tag, error))
        if not (dark_ok and lit_ok):
            report("NOTE the viewer was still rendering after %d s%s" % (int(RENDER_TIMEOUT_S), tag))
        check(not error, "%s renders without an error%s" % (LENS_ID, tag))
        mask = lit_mask(lit, dark)
        if mask is None:
            check(False, "the lit and no-light frames could be compared%s" % tag)
            return lit
        found = [r for r in regions(mask) if r[0] >= GHOST_REGION_MIN]
        stretched = [r for r in found if not (ASPECT_ROUND_MIN <= r[1] / float(r[2]) <= ASPECT_ROUND_MAX)]
        widest = max(found, key=lambda r: abs(r[1] / float(r[2]) - 1.0)) if found else None
        check(len(found) > 0, "%s has ghost regions of at least %d pixels%s (%d)" % (LENS_ID, GHOST_REGION_MIN, tag, len(found)))
        check(len(stretched) > 0, "%s has a stretched ghost%s: %d of %d regions have aspect outside [%.2f, %.2f]%s"
              % (LENS_ID, tag, len(stretched), len(found), ASPECT_ROUND_MIN, ASPECT_ROUND_MAX,
                 "" if widest is None else ", least round %dx%d px" % (widest[1], widest[2])))
        return lit

    def largest_region(node, gain):
        """The (pixel count, width, height) of the largest lit region of the ghosts at GHOST_GAIN, or None."""
        gain.set(0.0, 0.0, 0.0, 1.0)
        dark_ok = yield from wait_rendered()
        dark = grab_viewer()
        gain.set(GHOST_GAIN, GHOST_GAIN, GHOST_GAIN, 1.0)
        lit_ok = yield from wait_rendered()
        lit = grab_viewer()
        if not (dark_ok and lit_ok):
            report("NOTE the viewer was still rendering after %d s" % int(RENDER_TIMEOUT_S))
        error = gt.node_error(node)
        check(not error, "the isolated ghost renders without an error (%r)" % error)
        mask = lit_mask(lit, dark)
        if mask is None:
            check(False, "the lit and no-light frames could be compared")
            return None, lit
        found = regions(mask)
        return (max(found, key=lambda r: r[0]) if found else None), lit

    def find_streak_ghost(ghost, gain):
        """The first isolated ghost with a lit region that is a horizontal line, and that region, or (None, None)."""
        gain.set(0.0, 0.0, 0.0, 1.0)
        yield from wait_rendered()
        dark = grab_viewer()
        gain.set(GHOST_GAIN, GHOST_GAIN, GHOST_GAIN, 1.0)
        for index in range(STREAK_SCAN_LAST + 1):
            ghost.setValue(index)
            yield from wait_rendered()
            mask = lit_mask(grab_viewer(), dark)
            found = regions(mask) if mask is not None else []
            # The viewer can show a small transient blob that outnumbers a thin line's pixels, so any
            # region may be the line, not only the largest.
            lines = [r for r in found if r[1] >= STREAK_LINE_WIDTH_MIN and r[2] <= STREAK_LINE_HEIGHT_MAX]
            if lines:
                return index, max(lines, key=lambda r: r[1])
        return None, None

    def render_streak(node, output, gain):
        isolate = node.getParam("isolateGhost")
        ghost = node.getParam("ghost")
        size = node.getParam("lightSize")
        require(isolate is not None and ghost is not None, "LensFlare has the isolateGhost and ghost knobs")
        require(size is not None, "LensFlare has a lightSize knob")
        output.setValue(OUTPUT_FLARE)
        isolate.setValue(True)
        size.setValue(0.0)
        index, point = yield from find_streak_ghost(ghost, gain)
        require(index is not None, "a ghost among 0 to %d images a point light to a line at least %d px wide and at most %d px high"
                % (STREAK_SCAN_LAST, STREAK_LINE_WIDTH_MIN, STREAK_LINE_HEIGHT_MAX))
        size.setValue(STREAK_LIGHT_SIZE)
        streak, lit = yield from largest_region(node, gain)
        save_image(lit, "m1151_streak")
        require(streak is not None, "ghost %d is lit at Light Size %g" % (index, STREAK_LIGHT_SIZE))
        count, width, height = streak
        report("NOTE ghost %d: point light %s, Light Size %g degrees %dx%d px"
               % (index, "%dx%d px" % (point[1], point[2]), STREAK_LIGHT_SIZE, width, height))
        check(width / float(height) > STREAK_ASPECT_MIN, "the streak is horizontal: %dx%d px, aspect %.1f, want above %.1f"
              % (width, height, width / float(height), STREAK_ASPECT_MIN))
        check(height > STREAK_HEIGHT_MIN, "the streak is %d px high, want above %d" % (height, STREAK_HEIGHT_MIN))
        check(height > point[2], "Light Size %g makes the line taller: %d px, %d px for a point light"
              % (STREAK_LIGHT_SIZE, height, point[2]))
        size.setValue(0.0)
        isolate.setValue(False)

    def steps():
        gt.section("setup")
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
        browse = node.getParam("lensBrowse")
        output = node.getParam("output")
        light = node.getParam("light1Position")
        execution = node.getParam("execution")
        require(model is not None and lens is not None and browse is not None, "LensFlare has the lensModel, lens and lensBrowse knobs")
        require(output is not None, "LensFlare has an output parameter")
        require(light is not None, "the first light's Position knob exists")
        model.set("Database")
        width, height = project_format()
        light.set(LIGHT_U * width, LIGHT_V * height)
        report("NOTE format %gx%g, light at (%g, %g)" % (width, height, LIGHT_U * width, LIGHT_V * height))

        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        set_zoom("Fit")
        yield ("sleep", SETTLE_MS)

        yield from pick_from_browser(node, browse, lens)

        use_gpu, why = gpu_expected()
        use_gpu = use_gpu and execution is not None
        report("NOTE GPU pass: %s (%s)" % ("yes" if use_gpu else "no", why if execution is not None else "LensFlare has no execution knob"))
        frames = {}
        for device in (["cpu", "gpu"] if use_gpu else ["cpu"]):
            gt.section("render-" + device)
            if use_gpu:
                execution.setValue(EXECUTION[device])
            frames[device] = yield from render_device(node, output, gain, device)

        gt.section("streak")
        if use_gpu:
            execution.setValue(EXECUTION["cpu"])
        yield from render_streak(node, output, gain)

        if use_gpu:
            gt.section("parity")
            error = mean_abs_error(frames["cpu"], frames["gpu"])
            check(error is not None and error <= GPU_MEAN_ERROR_MAX,
                  "the GPU frame matches the CPU frame: mean absolute error %s of 255, want at most %.1f"
                  % ("n/a" if error is None else "%.2f" % error, GPU_MEAN_ERROR_MAX))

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
