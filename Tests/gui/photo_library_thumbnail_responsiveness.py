"""Checks the UI stays responsive while the Library renders take thumbnails in the background.

Usage, from the repository root:
  GUI_TEST_TIMEOUT=900 Tests/gui/run-gui-test.sh Tests/gui/photo_library_thumbnail_responsiveness.py

Builds 200 small JPEGs, each with its own take file (the Read of the image saved as a project, so every
take has distinct content and needs its own render), opens a catalog and imports them. The grid is then
scrolled from the Qt event loop, one step per timer tick, while the renderer works through the takes.
The gap between consecutive ticks is the frame time: it includes every other event the GUI thread
handled between two steps, so a render that blocks the GUI thread shows up as a long gap.

Asserts: no gap over MAX_GAP_MS; at least one thumbnail rendered during the scroll; the grid scrolls.
Notes: max and 95th percentile gap, frames, thumbnails rendered during the scroll.
Saves photo-library-thumbnails.png showing the rendered tiles.
"""
import glob
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 840
IMAGE_COUNT = 200
IMAGE_WIDTH = 256
IMAGE_HEIGHT = 170
IMPORT_TIMEOUT_S = 120.0
TICK_MS = 10
MIN_SCROLL_S = 8.0
MAX_SCROLL_S = 60.0
ENOUGH_RENDERED = 20
SCROLL_STEP_PX = 60
MAX_GAP_MS = 100.0
SETTLED_RENDERS = 12
SETTLE_TIMEOUT_S = 90.0
RESCAN_TIMEOUT_S = 120.0
TAKE_COUNT_ROLE = 0x0100 + 1 + 10

try:
    import NatronGui
    from PySide6.QtGui import QAction, QColor, QImage
    from PySide6.QtWidgets import QGraphicsView, QListView, QListWidget, QWidget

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

    def write_images(folder):
        os.makedirs(folder, exist_ok=True)
        for i in range(IMAGE_COUNT):
            name = os.path.join(folder, "img_%03d.jpg" % i)
            image = QImage(IMAGE_WIDTH, IMAGE_HEIGHT, QImage.Format_RGB32)
            image.fill(QColor.fromHsv((i * 7) % 360, 180, 220))
            require(image.save(name, "JPEG"), "write " + name)

    def percentile(values, fraction):
        ordered = sorted(values)
        return ordered[min(len(ordered) - 1, int(len(ordered) * fraction))]

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_thumbnail_responsiveness")
        photos = os.path.join(root, "photos")
        for stale in glob.glob(os.path.join(photos, "*.ntpz")):
            os.remove(stale)
        write_images(photos)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        gt.section("a take file per image")
        t0 = time.time()
        read = app.createReader(os.path.join(photos, "img_000.jpg"))
        require(read is not None, "create the take's Read")
        output = app.createNode("RenderOutput")
        require(output is not None, "create a RenderOutput", gt.plugin_problem("RenderOutput"))
        purpose = output.getParam("purpose")
        require(purpose is not None, "the RenderOutput has a purpose")
        purpose.set("thumbnail")
        require(output.connectInput(0, read), "wire the Read to the RenderOutput")
        filename = read.getParam("filename")
        require(filename is not None, "the Read has a filename")
        for i in range(IMAGE_COUNT):
            image = os.path.join(photos, "img_%03d.jpg" % i)
            filename.setValue(image)
            require(app.saveProjectAs(image + ".v001.ntpz"), "save the take file of " + image)
        report("NOTE wrote %d take files: %.1f s" % (IMAGE_COUNT, time.time() - t0))

        panel = gui.findChild(QWidget, "photoLibraryPanel")
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        require(new_catalog is not None and import_photos is not None, "the Library menu has the catalog actions")

        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")

        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos),
                                timeout_s=60.0)
        ok = yield ("until", lambda: (panel.property("natronPhotoLibraryRows") or 0) >= IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), IMPORT_TIMEOUT_S)
        require(ok, "the grid reaches %d rows (%r)" % (IMAGE_COUNT, panel.property("natronPhotoLibraryRows")))

        view = panel.findChild(QListView, "photoLibraryView")
        require(view is not None, "the grid exists")
        model = view.model()

        # Import records the images only; the take files beside them are found by a rescan.
        gt.section("rescan finds the takes")
        rescan = action_named(gui, "Rescan")
        require(rescan is not None, "the Library menu has Rescan")

        def takes_found():
            return sum(1 for r in range(model.rowCount()) if (model.data(model.index(r, 0), TAKE_COUNT_ROLE) or 0) > 0)

        rescan.trigger()
        ok = yield ("until", lambda: takes_found() == IMAGE_COUNT and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"),
                    RESCAN_TIMEOUT_S)
        require(ok, "every image has a take after the rescan (%d of %d)" % (takes_found(), IMAGE_COUNT))

        gt.section("scroll while rendering")
        view.window().activateWindow()
        view.setFocus()
        bar = view.verticalScrollBar()
        require(bar.maximum() > 0, "the grid scrolls (maximum %d)" % bar.maximum())

        def rendered():
            return int(model.property("natronPhotoLibraryRendered") or 0)

        def failed():
            return int(model.property("natronPhotoLibraryRenderFailed") or 0)

        rendered_before = rendered()
        check(rendered_before < IMAGE_COUNT, "renders are still pending when the scroll starts (%d rendered)" % rendered_before)
        gaps = []
        pos = 0
        direction = SCROLL_STEP_PX
        start = time.time()
        last = start
        while True:
            now = time.time()
            gaps.append((now - last) * 1000.0)
            last = now
            elapsed = now - start
            done = rendered() - rendered_before
            if elapsed >= MAX_SCROLL_S or (elapsed >= MIN_SCROLL_S and done >= ENOUGH_RENDERED):
                break
            pos += direction
            if pos >= bar.maximum():
                pos, direction = bar.maximum(), -SCROLL_STEP_PX
            elif pos <= 0:
                pos, direction = 0, SCROLL_STEP_PX
            bar.setValue(pos)
            view.viewport().repaint()
            yield ("sleep", TICK_MS)
        rendered_during = rendered() - rendered_before
        gaps = gaps[1:]
        worst = max(gaps)
        report("NOTE scroll %.1f s, %d frames, max gap %.1f ms, p95 gap %.1f ms, rendered during the scroll %d, failed %d"
               % (time.time() - start, len(gaps), worst, percentile(gaps, 0.95), rendered_during, failed()))
        check(rendered_during > 0, "thumbnails rendered during the scroll (%d)" % rendered_during)
        check(failed() == 0, "no take failed to render (%d)" % failed())
        check(worst <= MAX_GAP_MS, "no frame gap over %.0f ms (max %.1f ms)" % (MAX_GAP_MS, worst))

        gt.section("rendered tiles")
        bar.setValue(0)
        target = rendered() + SETTLED_RENDERS
        yield ("until", lambda: rendered() >= target, SETTLE_TIMEOUT_S)
        yield ("sleep", 1500)
        gt.shot("photo-library-thumbnails.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
