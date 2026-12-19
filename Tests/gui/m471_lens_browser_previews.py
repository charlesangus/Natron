"""M471 - Lens Browser Previews: the Flare tab of the lens browser opened from a LensFlare node renders
the node's flare through the selected lens, a different lens gives a different image, and changing
the selection while a preview renders cancels it without stalling the UI.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m471_lens_browser_previews.py <Natron>

Shots: m471_flare_preview_a.png and m471_flare_preview_b.png (the browser with each lens's Flare tab)
and m471_flare_a.png / m471_flare_b.png (the preview images themselves).
m471_grid_fisheyes.png is the thumbnail grid filtered to fisheyes.
Results and screenshots go where Tests/gui/run-gui-test.sh puts them; see guitest.py.
"""
import os
import re
import sys
import time
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
WATCHDOG_S = 240
SETTLE_MS = 700
PLUGIN_ID = "LensFlare"
TAB_NAME = "Flare"
TICK_MS = 10
MAX_STALL_MS = 100.0
MIN_DIFFERENT_PIXELS = 200
BRIGHT = 24
MIN_BRIGHT_FRACTION = 0.02
MIN_MEAN_LUMA = 4.0

try:
    import faulthandler

    from PySide6.QtCore import QItemSelectionModel, QTimer, Qt
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QListView, QTableView, QTabWidget, QToolButton

    import guitest as gt
    from guitest import check, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def browser():
        shown = [w for w in gt.widgets_of("LensBrowser") if w.isVisible()]
        return shown[0] if shown else None

    def child(dialog, kind, name):
        found = dialog.findChild(kind, name)
        require(found is not None, "the browser has its %s widget" % name)
        return found

    def flare_label(dialog):
        tabs = child(dialog, QTabWidget, "lensPreviews")
        for i in range(tabs.count()):
            if tabs.tabText(i) == TAB_NAME:
                tabs.setCurrentIndex(i)
                return child(tabs.widget(i), QLabel, "lensPreviewImage")
        require(False, "the browser has a %s preview tab" % TAB_NAME)

    def exposure_caption(dialog):
        return child(dialog, QLabel, "lensFlareExposure").text()

    def check_caption(dialog, which):
        text = exposure_caption(dialog)
        check(re.match(r"^Auto exposure [+\u2212]\d+\.\d stops$", text) is not None,
              "the %s preview is labelled with its auto exposure: '%s'" % (which, text))

    def preview_image(label):
        pixmap = label.pixmap()
        if pixmap is None or pixmap.isNull():
            return None
        return pixmap.toImage()

    def exposure_stats(image):
        """The fraction of sampled pixels brighter than BRIGHT and the mean Rec. 709 luma, 0-255."""
        bright = 0
        luma = 0.0
        samples = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                if max(c.red(), c.green(), c.blue()) > BRIGHT:
                    bright += 1
                luma += 0.2126 * c.red() + 0.7152 * c.green() + 0.0722 * c.blue()
                samples += 1
        return (bright / samples, luma / samples) if samples else (0.0, 0.0)

    def check_exposed(image, which):
        fraction, mean = exposure_stats(image)
        check(fraction >= MIN_BRIGHT_FRACTION,
              "the %s preview shows the ghosts, not only the light: %.2f%% of sampled pixels above %d, want %.0f%%"
              % (which, 100.0 * fraction, BRIGHT, 100.0 * MIN_BRIGHT_FRACTION))
        check(mean >= MIN_MEAN_LUMA,
              "the %s preview is exposed: mean luma %.2f, want at least %.1f" % (which, mean, MIN_MEAN_LUMA))

    def different_pixels(a, b):
        if a.size() != b.size():
            return max(a.width() * a.height(), b.width() * b.height())
        count = 0
        for y in range(0, a.height(), 2):
            for x in range(0, a.width(), 2):
                if a.pixel(x, y) != b.pixel(x, y):
                    count += 1
        return count

    class StallMeter:
        """Ticks on the event loop and keeps the longest gap between two ticks."""

        def __init__(self):
            self.longest_ms = 0.0
            self._last = time.time()
            self._timer = QTimer()
            self._timer.setInterval(TICK_MS)
            self._timer.timeout.connect(self._tick)

        def _tick(self):
            now = time.time()
            self.longest_ms = max(self.longest_ms, (now - self._last) * 1000.0)
            self._last = now

        def start(self):
            self._last = time.time()
            self.longest_ms = 0.0
            self._timer.start()

        def stop(self):
            self._timer.stop()

    def steps():
        node = app.createNode(PLUGIN_ID)
        require(node is not None, "create " + PLUGIN_ID, gt.plugin_problem(PLUGIN_ID))
        model = node.getParam("lensModel")
        browse = node.getParam("lensBrowse")
        require(model is not None and browse is not None, "the node has the lensModel and lensBrowse knobs")
        model.set("Database")
        yield ("sleep", SETTLE_MS)

        gt.section("open")
        browse.trigger()
        ok = yield ("until", lambda: browser() is not None, POLL_TIMEOUT_S)
        require(ok, "the lens browser opens from the Browse button")
        dialog = browser()
        table = child(dialog, QTableView, "lensTable")
        label = flare_label(dialog)
        rows = table.model().rowCount()
        require(rows >= 400, "the browser lists the database: %d lenses" % rows)
        row_a = 0
        row_b = rows // 2
        row_c = rows // 3
        row_d = (2 * rows) // 3

        gt.section("first-lens")
        table.selectRow(row_a)
        QApplication.processEvents()
        ok = yield ("until", lambda: preview_image(label) is not None, POLL_TIMEOUT_S)
        require(ok, "the Flare tab shows a preview of the first lens")
        image_a = preview_image(label).copy()
        check(image_a.width() == 480 and image_a.height() == 270,
              "the preview is 480x270: %dx%d" % (image_a.width(), image_a.height()))
        check_exposed(image_a, "first")
        check_caption(dialog, "first")
        yield ("sleep", SETTLE_MS)
        gt.shot("m471_flare_preview_a.png")
        image_a.save(os.path.join(gt.OUT, "m471_flare_a.png"))

        gt.section("second-lens")
        table.selectRow(row_b)
        QApplication.processEvents()
        check(preview_image(label) is None, "selecting another lens clears the old preview")
        check(exposure_caption(dialog) == "", "selecting another lens clears the exposure label")
        ok = yield ("until", lambda: preview_image(label) is not None, POLL_TIMEOUT_S)
        require(ok, "the Flare tab shows a preview of the second lens")
        image_b = preview_image(label).copy()
        check_exposed(image_b, "second")
        check_caption(dialog, "second")
        yield ("sleep", SETTLE_MS)
        gt.shot("m471_flare_preview_b.png")
        image_b.save(os.path.join(gt.OUT, "m471_flare_b.png"))
        differing = different_pixels(image_a, image_b)
        check(differing >= MIN_DIFFERENT_PIXELS,
              "the two lenses give different previews: %d sampled pixels differ" % differing)

        gt.section("responsive")
        meter = StallMeter()
        meter.start()
        table.selectRow(row_c)
        QApplication.processEvents()
        yield ("sleep", 30)
        table.selectRow(row_d)
        QApplication.processEvents()
        check(preview_image(label) is None, "the selection change cancels the preview in flight")
        ok = yield ("until", lambda: preview_image(label) is not None, POLL_TIMEOUT_S)
        meter.stop()
        check(ok, "the preview of the last selection arrives after a change mid-render")
        check(meter.longest_ms < MAX_STALL_MS,
              "the event loop never stalls for %.0f ms: longest gap %.1f ms" % (MAX_STALL_MS, meter.longest_ms))
        selected = table.model().index(row_d, 0).data(Qt.UserRole)
        details = child(dialog, QLabel, "lensDetails").text()
        check(str(selected).split("/", 1)[-1] in details, "the details describe the last selection %s" % selected)

        gt.section("grid")
        search = child(dialog, QLineEdit, "lensSearch")
        grid = child(dialog, QListView, "lensGrid")
        grid_button = child(dialog, QToolButton, "lensViewGrid")
        table_button = child(dialog, QToolButton, "lensViewTable")
        search.setText("fisheye")
        QApplication.processEvents()
        filtered = table.model().rowCount()
        check(0 < filtered < rows, "the fisheye search narrows the table: %d of %d lenses" % (filtered, rows))
        grid_button.click()
        QApplication.processEvents()
        check(grid.isVisible() and not table.isVisible(), "the Grid button shows the grid in place of the table")
        check(grid.model().rowCount() == filtered, "the grid shows the same filtered lenses as the table")
        from_archive = bool(grid.property("thumbnailsFromArchive"))
        check(from_archive, "the grid shows archive thumbnails, not cross-section diagrams")
        yield ("sleep", SETTLE_MS)
        gt.shot("m471_grid_fisheyes.png")
        last = filtered - 1
        grid.setCurrentIndex(grid.model().index(last, 0))
        grid.selectionModel().select(grid.model().index(last, 0), QItemSelectionModel.SelectionFlag.ClearAndSelect)
        QApplication.processEvents()
        picked = grid.model().index(last, 0).data(Qt.UserRole)
        check(dialog.property("selectedLensId") == picked, "selecting in the grid selects the same lens: %s" % picked)
        check(table.selectionModel().hasSelection(), "the table follows the grid selection")
        table_button.click()
        QApplication.processEvents()
        check(table.isVisible() and dialog.property("selectedLensId") == picked, "the Table button returns to the table with the lens still selected")
        search.setText("")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
