"""Records Library grid scrolling speed over a 100,000-image synthetic catalog (M685 gate: above 30 fps).

Usage, from the repository root, with a long timeout because the import dominates:
  GUI_TEST_TIMEOUT=1500 Tests/gui/run-gui-test.sh Tests/gui/photo_library_scroll_bench.py

The images are 100,000 hard links of one 1x1 PNG spread over 400 folders (a few KB of disk); they are
imported through the panel's Import Photos dialog. The grid is then scrolled for SCROLL_SECONDS in
fixed steps, repainting the viewport synchronously each step.

Asserts: the grid reaches 100,000 rows; scrolling stays above MIN_FPS.
Notes: import time, scroll fps, worst frame time, rows, and the model's thumbnail counters when
reachable from Python.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
IMPORT_TIMEOUT_S = 1200.0
WATCHDOG_S = 1400
IMAGE_COUNT = 100000
FOLDER_COUNT = 400
SCROLL_SECONDS = 5.0
SCROLL_STEP_PX = 400
MIN_FPS = 30.0

PNG_1X1 = (b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x00\x01\x00\x00\x00\x01\x08\x02\x00\x00\x00\x90wS\xde"
           b"\x00\x00\x00\x0cIDATx\x9cc\xf8\xcf\xc0\x00\x00\x03\x01\x01\x00\xc9\xfe\x92\xef\x00\x00\x00\x00IEND\xaeB`\x82")

try:
    import NatronGui
    from PySide6.QtCore import QTimer
    from PySide6.QtGui import QAction, QImage
    from PySide6.QtWidgets import QApplication, QGraphicsView, QListView, QListWidget, QWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def graph_up():
        guis = gui_widgets()
        return bool(guis) and any(gt.class_name(g) == "NodeGraph" and g.isVisible()
                                  for g in guis[0].findChildren(QGraphicsView))

    def action_named(gui, text):
        # Library actions live in the Library panel's menu; the rest are in the main window's menus.
        library = gui.findChild(QWidget, "photoLibraryMenu")
        candidates = (list(library.actions()) if library is not None else []) + list(gui.findChildren(QAction))
        for a in candidates:
            if a.text().replace("&", "").split("	")[0] == text:
                return a
        return None

    def write_catalog_images(photos):
        """Writes a 1x1 PNG per folder and hard-links it into that folder; returns the number of files."""
        os.makedirs(photos, exist_ok=True)
        per_folder = IMAGE_COUNT // FOLDER_COUNT
        for d in range(FOLDER_COUNT):
            # the masters live outside the imported folders
            master = os.path.join(photos, "master_%03d.png" % d)
            if not os.path.exists(master):
                image = QImage(1, 1, QImage.Format_RGB32)
                image.fill(0x808080)
                if not image.save(master, "PNG"):
                    with open(master, "wb") as f:
                        f.write(PNG_1X1)
            folder = os.path.join(photos, "set_%03d" % d)
            os.makedirs(folder, exist_ok=True)
            for i in range(per_folder):
                name = os.path.join(folder, "img_%05d.png" % i)
                if not os.path.exists(name):
                    os.link(master, name)
        return per_folder * FOLDER_COUNT

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_scroll_bench")
        photos = os.path.join(root, "src")
        t0 = time.time()
        count = write_catalog_images(photos)
        gt.report("NOTE write %d hard links: %.1f s" % (count, time.time() - t0))
        # the masters sit in the source root; import only the set_* folders
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        panel = gui.findChild(QWidget, "photoLibraryPanel")
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        require(new_catalog is not None and import_photos is not None, "the Library menu has the catalog actions")

        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")

        folders = [os.path.join(photos, "set_%03d" % d) for d in range(FOLDER_COUNT)]

        def add_sources(dialog):
            sources = dialog.findChild(QListWidget, "photoImportSources")
            for f in folders:
                sources.addItem(f)

        t0 = time.time()
        yield from gt.run_modal(import_photos, "PhotoImportDialog", add_sources, timeout_s=60.0)
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == count
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), IMPORT_TIMEOUT_S)
        gt.report("NOTE import %d images: %.1f s" % (count, time.time() - t0))
        require(ok, "the grid reaches %d rows (%r)" % (count, panel.property("natronPhotoLibraryRows")))

        view = panel.findChild(QListView, "photoLibraryView")
        require(view is not None, "the grid exists")
        model = view.model()
        view.window().activateWindow()
        view.setFocus()
        yield ("sleep", 1000)

        bar = view.verticalScrollBar()
        check(bar.maximum() > 0, "the grid scrolls (maximum %d)" % bar.maximum())

        gt.section("scroll")
        frames = 0
        worst = 0.0
        pos = 0
        direction = SCROLL_STEP_PX
        start = time.time()
        while time.time() - start < SCROLL_SECONDS:
            frame_start = time.time()
            pos += direction
            if pos >= bar.maximum():
                pos, direction = bar.maximum(), -SCROLL_STEP_PX
            elif pos <= 0:
                pos, direction = 0, SCROLL_STEP_PX
            bar.setValue(pos)
            view.viewport().repaint()
            QApplication.processEvents()
            worst = max(worst, time.time() - frame_start)
            frames += 1
        elapsed = time.time() - start
        fps = frames / elapsed
        rows = model.rowCount()
        gt.report("NOTE scroll fps: %.1f, worst frame ms: %.1f, rows: %d" % (fps, worst * 1000.0, rows))
        check(fps > MIN_FPS, "scrolling stays above %.0f fps (%.1f)" % (MIN_FPS, fps))

        yield ("sleep", 1500)
        r = panel.property("natronPhotoLibraryThumbsRequested")
        l = panel.property("natronPhotoLibraryThumbsLoaded")
        require(r is not None and l is not None, "the panel exposes its thumbnail counters")
        gt.report("NOTE thumbnails requested: %d, loaded: %d" % (r, l))
        check(r < rows // 10, "thumbnails are requested for visible rows only (%d of %d)" % (r, rows))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
