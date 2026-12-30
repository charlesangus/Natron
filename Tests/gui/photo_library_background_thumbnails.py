"""Checks the Library's background take thumbnails.

Usage, from the repository root:
  GUI_TEST_TIMEOUT=900 Tests/gui/run-gui-test.sh Tests/gui/photo_library_background_thumbnails.py

Builds IMAGE_COUNT small JPEGs of distinct colours, each with its own take file, opens a catalog,
imports them (which records their takes) and rescans, with the grid never scrolled. Asserts:
  - with the option on, every take gets a rendered thumbnail while "Thumbnails: N left" counts down,
    and tiles that were never on screen show their image's colour as soon as they are scrolled to;
  - the event loop has no gap over MAX_GAP_MS while that fill runs, nor during a timer-driven scroll
    while a second fill runs;
  - the child process runs at nice 19, and is stopped (state T) while a viewer renders and runs again
    afterwards;
  - a Regenerate on a tile on screen while a slow take renders in the background is served first, by
    the same child, with no event-loop gap over MAX_GAP_MS;
  - the CR2 fixture's main take, opened from the Library, gets its tile within RAW_TILE_BOUND_S;
  - saving a take with a visibly different graph refreshes its tile with no interaction;
  - the Library menu's Background Thumbnails action and the photoBackgroundThumbnails Preferences knob
    follow each other; with the option off, Regenerate Thumbnails on a tile that is not on screen
    renders nothing, and turning the option on renders it; with it on, Regenerate renders it again;
  - while thumbnails render, the Progress panel shows exactly one "Stills Library Thumbnails" task
    counting them; cancelling it kills the child, renders nothing more and unchecks Background
    Thumbnails while the Preferences knob keeps its value; the task goes once the work is done and the
    child has exited on idle;
  - quitting the application while the child renders leaves no thumbnail child running.

Shots: photo-library-bg-fill.png (mid-fill), photo-library-bg-complete.png, photo-library-bg-bottom.png
(tiles that were never on screen), photo-library-bg-before-edit.png, photo-library-bg-after-edit.png,
photo-library-bg-menu.png (Library menu open), photo-library-bg-prefs.png (Preferences),
photo-library-bg-off.png (option off, take saved).
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 840
IMAGE_COUNT = 100
IMAGE_WIDTH = 256
IMAGE_HEIGHT = 170
# An image no longer than the thumbnail renders at full size, so render scale cannot speed up its
# take: the Median keeps it slow in the child, which renders on the CPU.
BIG_SIZE = 512
BIG_TAKE_MEDIAN = 60
VIEWER_MEDIAN = 20
IMPORT_TIMEOUT_S = 120.0
RESCAN_TIMEOUT_S = 120.0
FILL_START_TIMEOUT_S = 120.0
FILL_TIMEOUT_S = 300.0
TILE_TIMEOUT_S = 90.0
TICK_MS = 10
MAX_GAP_MS = 100.0
SCROLL_STEP_PX = 60
MIN_SCROLL_S = 8.0
MAX_SCROLL_S = 60.0
ENOUGH_RENDERED = 10
OFF_QUIET_MS = 4000
VIEWER_TIMEOUT_S = 40.0
TAKEOVER_TIMEOUT_S = 60.0
RAW_FIXTURE = "canon-eos-5d-mark-iii.cr2"
RAW_TIMEOUT_S = 120.0
RAW_TILE_BOUND_S = 30.0
WIGGLE_EVERY_TICKS = 5
EDIT_DARK = 0.1
EDIT_LIGHT = 0.5
MIN_BRIGHTNESS_STEP = 40
HUE_TOLERANCE = 25
MIN_SATURATION_SPREAD = 40
NICE_FIELD = 19
THUMBNAIL_TASK = "Stills Library Thumbnails"
PROGRESS_CONTROLS_COLUMN = 3
WORKER_GONE_TIMEOUT_S = 15.0
QUIT_TIMEOUT_MS = 30000
ROLE_BASE = 0x0100 + 1
FILE_NAME_ROLE = ROLE_BASE + 2

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QMetaObject, QItemSelectionModel, QTimer
    from PySide6.QtGui import QAction, QColor, QImage
    from PySide6.QtWidgets import (QApplication, QGraphicsView, QLabel, QListView, QListWidget, QMenu,
                                   QTabWidget, QToolButton, QTreeView, QWidget)

    import guitest as gt
    from guitest import check, report, require

    import shutil

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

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
            if a.text().replace("&", "").split("\t")[0] == text:
                return a
        return None

    def thumbnail_task_rows():
        """(table view, row) of every Progress panel row named THUMBNAIL_TASK. The panel wrappers
        are held: an item view's wrapper dies with a temporary parent wrapper."""
        rows = []
        for progress in gt.widgets_of("ProgressPanel"):
            hold(progress)
            for table in progress.findChildren(QTreeView):
                hold(table)
                items = table.model()
                if items is None:
                    continue
                for row in range(items.rowCount()):
                    if items.index(row, 0).data() == THUMBNAIL_TASK:
                        rows.append((table, row))
        return rows

    def thumbnail_task_cancel_button():
        rows = thumbnail_task_rows()
        if len(rows) != 1:
            return None
        table, row = rows[0]
        controls = table.indexWidget(table.model().index(row, PROGRESS_CONTROLS_COLUMN))
        if controls is None:
            return None
        return hold(controls.findChild(QWidget, "progressTaskCancelButton"))

    def image_name(folder, i):
        return os.path.join(folder, "img_%03d.jpg" % i)

    def expected_hue(i):
        return (i * 7) % 360

    def write_images(folder):
        os.makedirs(folder, exist_ok=True)
        for i in range(IMAGE_COUNT):
            image = QImage(IMAGE_WIDTH, IMAGE_HEIGHT, QImage.Format_RGB32)
            image.fill(QColor.fromHsv(expected_hue(i), 180, 220))
            require(image.save(image_name(folder, i), "JPEG"), "write " + image_name(folder, i))

    def percentile(values, fraction):
        ordered = sorted(values)
        return ordered[min(len(ordered) - 1, int(len(ordered) * fraction))]

    def hue_distance(a, b):
        d = abs(a - b) % 360
        return min(d, 360 - d)

    def find_worker():
        """(pid, state, nice) of the thumbnail child of this process, or None."""
        me = os.getpid()
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            try:
                with open("/proc/%s/stat" % entry) as f:
                    stat = f.read()
                with open("/proc/%s/cmdline" % entry, "rb") as f:
                    cmdline = f.read()
            except OSError:
                continue
            fields = stat.rpartition(")")[2].split()
            if len(fields) <= NICE_FIELD - 3 or int(fields[1]) != me or b"NatronRenderer" not in cmdline:
                continue
            return int(entry), fields[0], int(fields[NICE_FIELD - 3])
        return None

    def live_workers(pids):
        """Pids of thumbnail children still running: any process passed in pids, or any child of this
        process started with the worker switch. A zombie has ended, and reads as an empty command line."""
        me = os.getpid()
        found = []
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            try:
                with open("/proc/%s/stat" % entry) as f:
                    stat = f.read()
                with open("/proc/%s/cmdline" % entry, "rb") as f:
                    cmdline = f.read()
            except OSError:
                continue
            fields = stat.rpartition(")")[2].split()
            if fields[0] in ("Z", "X"):
                continue
            if int(entry) in pids or (int(fields[1]) == me and b"--photo-thumbnail-worker" in cmdline):
                found.append(int(entry))
        return found

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_background_thumbnails")
        photos = os.path.join(root, "photos")
        write_images(photos)
        big_folder = os.path.join(root, "big")
        os.makedirs(big_folder, exist_ok=True)
        big_image = os.path.join(big_folder, "big.jpg")
        big = QImage(BIG_SIZE, BIG_SIZE, QImage.Format_RGB32)
        big.fill(QColor(200, 120, 40))
        require(big.save(big_image, "JPEG"), "write " + big_image)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        gt.section("a take file per image")
        t0 = time.time()
        read = hold(app.createReader(image_name(photos, 1)))
        require(read is not None, "create the take's Read")
        output = hold(app.createNode("RenderOutput"))
        require(output is not None, "create a RenderOutput", gt.plugin_problem("RenderOutput"))
        purpose = output.getParam("purpose")
        require(purpose is not None, "the RenderOutput has a purpose")
        purpose.set("thumbnail")
        require(output.connectInput(0, read), "wire the Read to the RenderOutput")
        filename = read.getParam("filename")
        require(filename is not None, "the Read has a filename")
        # The last take saved stays open, so it is the first image's: its tile is on screen.
        for i in list(range(1, IMAGE_COUNT)) + [0]:
            filename.setValue(image_name(photos, i))
            require(app.saveProjectAs(image_name(photos, i) + ".v001.ntpz"), "save the take file of image %d" % i)
        report("NOTE wrote %d take files: %.1f s" % (IMAGE_COUNT, time.time() - t0))

        panel = gui.findChild(QWidget, "photoLibraryPanel")
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        rescan = action_named(gui, "Rescan")
        background = action_named(gui, "Background Thumbnails")
        regenerate = action_named(gui, "Regenerate Thumbnails")
        save_project = action_named(gui, "Save Project")
        require(all(a is not None for a in (new_catalog, import_photos, rescan, background, regenerate, save_project)),
                "the Library menu has the catalog, thumbnail and save actions")
        require(background.objectName() == "photoLibraryBackgroundThumbnailsAction" and background.isCheckable(),
                "Background Thumbnails is a checkable action named photoLibraryBackgroundThumbnailsAction")
        require(regenerate.objectName() == "photoLibraryRegenerateThumbnailsAction",
                "Regenerate Thumbnails is named photoLibraryRegenerateThumbnailsAction")
        settings = NatronEngine.natron.getSettings()
        knob = settings.getParam("photoBackgroundThumbnails")
        require(knob is not None, "Preferences have photoBackgroundThumbnails")

        gt.section("catalog")
        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")
        check(knob.getValue() is True and background.isChecked(), "the option defaults to on, in the knob and the menu")

        # With the option on, the scan starts as soon as the catalog holds takes.
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos),
                                timeout_s=60.0)
        ok = yield ("until", lambda: (panel.property("natronPhotoLibraryRows") or 0) >= IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), IMPORT_TIMEOUT_S)
        require(ok, "the grid reaches %d rows (%r)" % (IMAGE_COUNT, panel.property("natronPhotoLibraryRows")))

        view = panel.findChild(QListView, "photoLibraryView")
        status = panel.findChild(QLabel, "photoLibraryStatus")
        require(view is not None and status is not None, "the grid and the status label exist")
        model = view.model()
        bar = view.verticalScrollBar()
        view.window().activateWindow()

        def rendered():
            return int(model.property("natronPhotoLibraryRendered") or 0)

        def failed():
            return int(model.property("natronPhotoLibraryRenderFailed") or 0)

        def remaining():
            m = re.search(r"(?:^| \u00b7 )Thumbnails: (\d+) left$", status.text())
            return int(m.group(1)) if m else 0

        def idle():
            return (not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"))

        def takes_found():
            return sum(1 for r in range(model.rowCount())
                       if (model.data(model.index(r, 0), ROLE_BASE + 10) or 0) > 0)

        def file_index(row):
            m = re.match(r"img_(\d+)\.jpg", str(model.data(model.index(row, 0), FILE_NAME_ROLE)))
            return int(m.group(1)) if m else -1

        def on_screen(row):
            return view.visualRect(model.index(row, 0)).intersects(view.viewport().rect())

        def fully_on_screen(row):
            return view.viewport().rect().contains(view.visualRect(model.index(row, 0)))

        def tile_colour(row):
            """The most colourful pixel in the middle of the tile's picture, as (r, g, b)."""
            rect = view.visualRect(model.index(row, 0))
            image = view.viewport().grab().toImage()
            best = (0, 0, 0)
            for fx in (0.35, 0.5, 0.65):
                for fy in (0.25, 0.35, 0.45):
                    x = rect.left() + int(rect.width() * fx)
                    y = rect.top() + int(rect.height() * fy)
                    if 0 <= x < image.width() and 0 <= y < image.height():
                        c = image.pixelColor(x, y)
                        p = (c.red(), c.green(), c.blue())
                        if max(p) - min(p) > max(best) - min(best):
                            best = p
            return best

        def is_picture(colour):
            return max(colour) - min(colour) >= MIN_SATURATION_SPREAD

        gt.section("fill without scrolling")
        rescan.trigger()
        ok = yield ("until", lambda: remaining() > 0, FILL_START_TIMEOUT_S)
        require(ok, "the status line counts thumbnails left (%r)" % status.text())
        check(re.search(r"(?:^| \u00b7 )Thumbnails: \d+ left$", status.text()) is not None, "the status shows 'Thumbnails: N left', after any job message (%r)" % status.text())
        first_page = {r for r in range(model.rowCount()) if on_screen(r)}
        last_row = model.rowCount() - 1
        require(model.rowCount() >= IMAGE_COUNT and bar.maximum() > 0 and last_row not in first_page,
                "the grid has rows below the first page (%d rows, %d on screen)" % (model.rowCount(), len(first_page)))
        require(bar.value() == 0, "the grid is not scrolled")
        gt.shot("photo-library-bg-fill.png")
        ok = yield ("until", lambda: len(thumbnail_task_rows()) == 1, FILL_START_TIMEOUT_S)
        check(ok, "the Progress panel shows one %r task while the fill runs (%d rows)" % (THUMBNAIL_TASK, len(thumbnail_task_rows())))
        check(panel.property("natronPhotoLibraryThumbnailTask") is True, "the panel reports its thumbnail task")

        gaps = []
        worker = None
        last = time.time()
        start = last
        while remaining() > 0 or not idle():
            now = time.time()
            gaps.append((now - last) * 1000.0)
            last = now
            found = find_worker()
            if found is not None:
                worker = found
            if now - start > FILL_TIMEOUT_S:
                break
            yield ("sleep", TICK_MS)
        gaps = gaps[1:]
        ok = yield ("until", lambda: takes_found() == IMAGE_COUNT and idle(), RESCAN_TIMEOUT_S)
        check(ok, "every image has a take (%d of %d)" % (takes_found(), IMAGE_COUNT))
        report("NOTE fill %.1f s, %d ticks, max gap %.1f ms, p95 gap %.1f ms, rendered %d, failed %d"
               % (time.time() - start, len(gaps), max(gaps), percentile(gaps, 0.95), rendered(), failed()))
        check(remaining() == 0, "no thumbnail is left (%r)" % status.text())
        check(rendered() >= IMAGE_COUNT, "every take rendered (%d of %d)" % (rendered(), IMAGE_COUNT))
        check(failed() == 0, "no take failed to render (%d)" % failed())
        check(bar.value() == 0, "the grid was never scrolled")
        check(max(gaps) <= MAX_GAP_MS, "no event-loop gap over %.0f ms during the fill (max %.1f ms)" % (MAX_GAP_MS, max(gaps)))
        require(worker is not None, "a NatronRenderer child was seen while the fill ran")
        check(worker[2] == 19, "the child's nice value is 19 (pid %d, nice %d)" % (worker[0], worker[2]))
        gt.shot("photo-library-bg-complete.png")

        gt.section("tiles that were never on screen")
        bar.setValue(bar.maximum())
        view.viewport().repaint()
        bottom = []

        def bottom_tiles_ready():
            # A tile cut off at the top edge shows only its caption, so its picture cannot be sampled.
            rows = [r for r in range(model.rowCount()) if fully_on_screen(r) and r not in first_page]
            bottom[:] = rows
            return bool(rows) and all(is_picture(tile_colour(r)) for r in rows)

        ok = yield ("until", bottom_tiles_ready, TILE_TIMEOUT_S)
        check(ok, "every tile that was never on screen shows a picture (%d tiles)" % len(bottom))
        wrong = []
        for r in bottom:
            i = file_index(r)
            c = QColor(*tile_colour(r))
            if i < 0 or hue_distance(c.hue(), expected_hue(i)) > HUE_TOLERANCE:
                wrong.append((r, i, c.hue()))
        check(not wrong, "those tiles show their own image's hue (wrong: %r)" % wrong[:5])
        gt.shot("photo-library-bg-bottom.png")
        bar.setValue(0)
        yield ("sleep", SETTLE_MS)

        gt.section("a saved take refreshes its tile")
        row0 = next(r for r in range(model.rowCount()) if file_index(r) == 0)
        require(on_screen(row0), "the first image's tile is on screen")
        before_colour = tile_colour(row0)
        check(is_picture(before_colour), "the tile shows its picture before the edit %r" % (before_colour,))
        gt.shot("photo-library-bg-before-edit.png")
        grade = hold(app.createNode("Grade"))
        require(grade is not None, "create a Grade", gt.plugin_problem("Grade"))
        # connectInput refuses an input that is already connected, and the RenderOutput's holds the Read.
        output.disconnectInput(0)
        require(grade.connectInput(0, read) and output.connectInput(0, grade), "wire the Grade between the Read and the RenderOutput")
        gain = hold(grade.getParam("multiply"))
        require(gain is not None, "the Grade has a multiply parameter")
        gain.set(EDIT_DARK, EDIT_DARK, EDIT_DARK, 1.0)
        yield ("sleep", SETTLE_MS)
        require(save_project.isEnabled(), "Save Project is enabled")
        rendered_before = rendered()
        save_project.trigger()
        ok = yield ("until", lambda: max(tile_colour(row0)) <= max(before_colour) - MIN_BRIGHTNESS_STEP, TILE_TIMEOUT_S)
        dark_colour = tile_colour(row0)
        check(ok, "the tile darkened with no interaction (%r to %r)" % (before_colour, dark_colour))
        check(rendered() > rendered_before, "the refresh was a render (%d to %d)" % (rendered_before, rendered()))
        gt.shot("photo-library-bg-after-edit.png")

        gt.section("menu and preferences")
        button = panel.findChild(QToolButton, "photoLibraryMenuButton")
        library_menu = panel.findChild(QMenu, "photoLibraryMenu")
        require(button is not None and library_menu is not None, "the panel has a Library menu button")
        texts = [a.text().replace("&", "").split("\t")[0] for a in library_menu.actions()]
        check("Background Thumbnails" in texts and "Regenerate Thumbnails" in texts,
              "the Library menu lists both thumbnail actions")
        library_menu.popup(button.mapToGlobal(button.rect().bottomLeft()))
        yield ("sleep", SETTLE_MS)
        gt.shot("photo-library-bg-menu.png")
        library_menu.close()
        popup = QApplication.activePopupWidget()
        if isinstance(popup, QMenu):
            popup.close()
        yield ("sleep", SETTLE_MS)

        QMetaObject.invokeMethod(gui, "showSettings")

        def open_prefs():
            for w in gt.widgets_of("PreferencesPanel"):
                if w.isVisible():
                    return w
            return None

        ok = yield ("until", lambda: open_prefs() is not None, 20.0)
        check(ok, "the Preferences window opens")
        prefs = open_prefs()
        if prefs is not None:
            for tabs in prefs.findChildren(QTabWidget):
                for t in range(tabs.count()):
                    if tabs.tabText(t).replace("&", "") == "Project Setup":
                        tabs.setCurrentIndex(t)
            yield ("sleep", SETTLE_MS)
            gt.shot("photo-library-bg-prefs.png")
            prefs.close()
            yield ("until", lambda: open_prefs() is None, 20.0)

        gt.section("option off")
        background.trigger()
        yield ("sleep", SETTLE_MS)
        check(not background.isChecked(), "the action is unchecked")
        check(knob.getValue() is False, "the Preferences knob follows the action")
        edit_colour = tile_colour(row0)
        gain.set(EDIT_LIGHT, EDIT_LIGHT, EDIT_LIGHT, 1.0)
        yield ("sleep", SETTLE_MS)
        rendered_before = rendered()
        save_project.trigger()
        ok = yield ("until", lambda: max(tile_colour(row0)) >= max(edit_colour) + MIN_BRIGHTNESS_STEP, TILE_TIMEOUT_S)
        check(ok, "a take on screen still refreshes with the option off (%r to %r)" % (edit_colour, tile_colour(row0)))
        check(remaining() == 0, "no background work is queued after the save (%r)" % status.text())
        check(rendered() - rendered_before <= 1, "the save rendered only its own tile (%d renders)" % (rendered() - rendered_before))
        gt.shot("photo-library-bg-off.png")

        hidden_row = last_row
        require(not on_screen(hidden_row), "the last tile is off screen")
        view.selectionModel().select(model.index(hidden_row, 0), QItemSelectionModel.ClearAndSelect)
        yield ("sleep", SETTLE_MS)
        rendered_before = rendered()
        regenerate.trigger()
        yield ("sleep", OFF_QUIET_MS)
        check(rendered() == rendered_before, "Regenerate renders an off-screen tile nowhere while the option is off (%d to %d)"
              % (rendered_before, rendered()))
        check(remaining() == 0, "nothing is queued while the option is off (%r)" % status.text())

        gt.section("option on")
        knob.setValue(True)
        yield ("sleep", SETTLE_MS)
        check(background.isChecked(), "the action follows the Preferences knob")
        ok = yield ("until", lambda: rendered() > rendered_before and remaining() == 0 and idle(), TILE_TIMEOUT_S)
        check(ok, "turning the option on renders the missing thumbnail (%d to %d)" % (rendered_before, rendered()))
        rendered_before = rendered()
        regenerate.trigger()
        ok = yield ("until", lambda: rendered() > rendered_before and remaining() == 0 and idle(), TILE_TIMEOUT_S)
        check(ok, "Regenerate Thumbnails renders the take again (%d to %d)" % (rendered_before, rendered()))
        view.clearSelection()

        gt.section("the Progress panel task cancels the thumbnails")
        # Only tiles off screen are regenerated, so the cancel below runs with the on-screen tiles
        # still asking for their thumbnails.
        selection = view.selectionModel()
        for row in range(model.rowCount()):
            if not on_screen(row):
                selection.select(model.index(row, 0), QItemSelectionModel.Select)
        yield ("sleep", SETTLE_MS)
        rendered_before_regenerate = rendered()
        regenerate.trigger()
        # The cancel drops regenerations whose thumbnails are not yet discarded, so it waits for a
        # render of one: the takes after it are missing and have work left for the re-enable.
        ok = yield ("until", lambda: rendered() > rendered_before_regenerate and find_worker() is not None
                    and thumbnail_task_cancel_button() is not None, FILL_START_TIMEOUT_S)
        require(ok, "the background renders show as one %r task (%d rows, worker %r)"
                % (THUMBNAIL_TASK, len(thumbnail_task_rows()), find_worker()))
        knob_before = knob.getValue()
        thumbnail_task_cancel_button().click()
        ok = yield ("until", lambda: find_worker() is None, WORKER_GONE_TIMEOUT_S)
        check(ok, "cancelling the task stops the child (%r)" % (find_worker(),))
        check(not background.isChecked(), "cancelling the task unchecks Background Thumbnails")
        check(knob.getValue() == knob_before, "the Preferences knob keeps its value (%r)" % knob.getValue())
        check(not thumbnail_task_rows(), "the task is off the Progress panel")
        check(remaining() == 0, "nothing is left queued (%r)" % status.text())
        rendered_before = rendered()
        yield ("sleep", OFF_QUIET_MS)
        check(rendered() == rendered_before, "nothing renders after the cancel (%d to %d)" % (rendered_before, rendered()))
        check(find_worker() is None, "no child starts again after the cancel")
        view.viewport().update()
        yield ("sleep", OFF_QUIET_MS)
        check(find_worker() is None, "tiles on screen do not restart the child after the cancel")
        check(rendered() == rendered_before, "tiles on screen render nothing after the cancel (%d to %d)" % (rendered_before, rendered()))
        view.clearSelection()
        background.trigger()
        yield ("sleep", SETTLE_MS)
        check(background.isChecked() and knob.getValue() is True, "Background Thumbnails turns back on")
        ok = yield ("until", lambda: rendered() > rendered_before, TILE_TIMEOUT_S)
        check(ok, "turning it back on resumes the renders (%d to %d)" % (rendered_before, rendered()))

        gt.section("responsiveness while scrolling")
        regenerate.trigger()
        ok = yield ("until", lambda: remaining() > 0, FILL_START_TIMEOUT_S)
        require(ok, "Regenerate on every tile queues background work (%r)" % status.text())
        scroll_gaps = []
        pos = 0
        direction = SCROLL_STEP_PX
        rendered_before = rendered()
        start = time.time()
        last = start
        while True:
            now = time.time()
            scroll_gaps.append((now - last) * 1000.0)
            last = now
            elapsed = now - start
            if elapsed >= MAX_SCROLL_S or (elapsed >= MIN_SCROLL_S and rendered() - rendered_before >= ENOUGH_RENDERED):
                break
            pos += direction
            if pos >= bar.maximum():
                pos, direction = bar.maximum(), -SCROLL_STEP_PX
            elif pos <= 0:
                pos, direction = 0, SCROLL_STEP_PX
            bar.setValue(pos)
            view.viewport().repaint()
            yield ("sleep", TICK_MS)
        scroll_gaps = scroll_gaps[1:]
        report("NOTE scroll %.1f s, %d frames, max gap %.1f ms, p95 gap %.1f ms, rendered during the scroll %d"
               % (time.time() - start, len(scroll_gaps), max(scroll_gaps), percentile(scroll_gaps, 0.95),
                  rendered() - rendered_before))
        check(rendered() > rendered_before, "thumbnails rendered during the scroll (%d)" % (rendered() - rendered_before))
        check(max(scroll_gaps) <= MAX_GAP_MS, "no event-loop gap over %.0f ms while scrolling (max %.1f ms)"
              % (MAX_GAP_MS, max(scroll_gaps)))
        bar.setValue(0)

        gt.section("the child stops while a viewer renders")
        # The renderer only stops a child whose job outlives its first viewer check, and starts no job
        # while a viewer renders, so the stop needs a job that is already running and runs for seconds:
        # the big image through a wide Median, rendered from a take of its own.
        ok = yield ("until", lambda: remaining() == 0 and idle(), FILL_TIMEOUT_S)
        require(ok, "the earlier background work is done (%r)" % status.text())
        big_read = hold(app.createReader(big_image))
        median = hold(app.createNode("Median"))
        require(big_read is not None and median is not None, "create the big Read and a Median", gt.plugin_problem("Median"))
        require(median.connectInput(0, big_read), "wire the big Read to the Median")
        size = hold(median.getParam("size"))
        require(size is not None, "the Median has a size")
        size.set(BIG_TAKE_MEDIAN)
        output.disconnectInput(0)
        require(output.connectInput(0, median), "wire the Median to the RenderOutput")
        require(app.saveProjectAs(big_image + ".v001.ntpz"), "save the big image's take")
        viewer = hold(app.getNode("Viewer1") or app.createNode("Viewer"))
        require(viewer is not None, "the project has a Viewer")
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(big_folder),
                                timeout_s=60.0)

        def big_takes():
            return sum(int(model.data(model.index(r, 0), ROLE_BASE + 10) or 0) for r in range(model.rowCount())
                       if str(model.data(model.index(r, 0), FILE_NAME_ROLE)) == "big.jpg")

        ok = yield ("until", lambda: (panel.property("natronPhotoLibraryRows") or 0) > IMAGE_COUNT and idle(), IMPORT_TIMEOUT_S)
        require(ok, "the big image is imported (%r rows)" % panel.property("natronPhotoLibraryRows"))
        require(big_takes() > 0, "the import finds the big image's take")

        def worker_state():
            found = find_worker()
            return found[1] if found is not None else None

        ok = yield ("until", lambda: worker_state() == "R", FILL_START_TIMEOUT_S)
        require(ok, "the child is rendering the big take before the viewer renders (%r)" % (find_worker(),))
        require(viewer.connectInput(0, median), "wire the Median to the Viewer")
        seen_stopped = False
        ticks = 0
        wiggle = 0
        start = time.time()
        while time.time() - start < VIEWER_TIMEOUT_S:
            if ticks % WIGGLE_EVERY_TICKS == 0:
                wiggle += 1
                # A size never used before, so the viewer renders rather than showing a cached frame.
                size.set(VIEWER_MEDIAN + wiggle)
            ticks += 1
            found = find_worker()
            if found is not None and found[1] == "T":
                seen_stopped = True
                break
            yield ("sleep", 20)
        check(seen_stopped, "the child was stopped while the viewer rendered")
        ok = yield ("until", lambda: (lambda w: w is None or w[1] != "T")(find_worker()), VIEWER_TIMEOUT_S)
        check(ok, "the child runs again once the viewer is done")

        gt.section("the Progress panel task ends with the work")
        ok = yield ("until", lambda: remaining() == 0 and idle() and find_worker() is None
                    and not thumbnail_task_rows(), FILL_TIMEOUT_S)
        check(ok, "the task leaves the Progress panel once the child exits on idle (%d rows, worker %r)"
              % (len(thumbnail_task_rows()), find_worker()))
        check(panel.property("natronPhotoLibraryThumbnailTask") is False, "the panel reports no thumbnail task")

        gt.section("a visible request takes the child from a background render")

        def big_row():
            return next((r for r in range(model.rowCount())
                         if str(model.data(model.index(r, 0), FILE_NAME_ROLE)) == "big.jpg"
                         and (model.data(model.index(r, 0), ROLE_BASE + 10) or 0) > 0), -1)

        slow_row = big_row()
        require(slow_row >= 0, "the grid has the big image's row")
        # Only a tile off screen is regenerated in the background.
        if on_screen(slow_row):
            bar.setValue(bar.maximum() if bar.value() == 0 else 0)
            view.viewport().repaint()
            yield ("sleep", SETTLE_MS)
        require(not on_screen(slow_row), "the big image's tile is off screen")
        shown = [r for r in range(model.rowCount()) if fully_on_screen(r) and r != slow_row]
        require(shown, "a tile is fully on screen")
        visible_row = shown[0]
        view.selectionModel().select(model.index(slow_row, 0), QItemSelectionModel.ClearAndSelect)
        yield ("sleep", SETTLE_MS)
        regenerate.trigger()
        ok = yield ("until", lambda: worker_state() == "R" and remaining() > 0, FILL_START_TIMEOUT_S)
        require(ok, "the child renders the big take in the background (%r, %r)" % (find_worker(), status.text()))
        takeover_pid = find_worker()[0]
        rendered_before = rendered()
        view.selectionModel().select(model.index(visible_row, 0), QItemSelectionModel.ClearAndSelect)
        regenerate.trigger()
        view.viewport().update()
        takeover_gaps = []
        pids = set()
        background_left = None
        start = time.time()
        last = start
        while time.time() - start < TAKEOVER_TIMEOUT_S:
            now = time.time()
            takeover_gaps.append((now - last) * 1000.0)
            last = now
            found = find_worker()
            if found is not None:
                pids.add(found[0])
            if rendered() > rendered_before:
                background_left = remaining()
                break
            yield ("sleep", TICK_MS)
        takeover_gaps = takeover_gaps[1:]
        takeover_s = time.time() - start
        report("NOTE visible during background %.1f s, max gap %.1f ms" % (takeover_s, max(takeover_gaps or [0.0])))
        require(rendered() > rendered_before, "the visible tile renders while the big take is pending")
        check(background_left is not None and background_left > 0,
              "the visible tile renders before the big take (%r left)" % background_left)
        check(pids == {takeover_pid}, "the same child serves both (%d, seen %r)" % (takeover_pid, sorted(pids)))
        check(max(takeover_gaps or [0.0]) <= MAX_GAP_MS, "no event-loop gap over %.0f ms during the take-over (max %.1f ms)"
              % (MAX_GAP_MS, max(takeover_gaps or [0.0])))
        view.clearSelection()
        ok = yield ("until", lambda: remaining() == 0 and idle(), FILL_TIMEOUT_S)
        check(ok, "the big take finishes after the take-over (%r)" % status.text())
        check(find_worker() is None or find_worker()[0] == takeover_pid,
              "the big take finished on the same child (%r)" % (find_worker(),))

        gt.section("a raw take's thumbnail")
        fixture = os.path.join(gt.FIXTURES, "raw", RAW_FIXTURE)
        # A checkout without Git LFS has pointer files, which no reader decodes.
        if os.path.exists(fixture) and os.path.getsize(fixture) > (1 << 20):
            raw_folder = os.path.join(root, "raw")
            os.makedirs(raw_folder, exist_ok=True)
            raw_name = "raw.cr2"
            shutil.copyfile(fixture, os.path.join(raw_folder, raw_name))
            # Opening the take replaces the project, which must not ask whether to save it.
            require(app.saveProjectAs(os.path.join(gt.OUT, "photo_library_background_thumbnails_before_raw.ntpz")),
                    "save the project before opening the raw take")
            rows_before = panel.property("natronPhotoLibraryRows") or 0
            yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                    lambda d: d.findChild(QListWidget, "photoImportSources").addItem(raw_folder),
                                    timeout_s=60.0)
            ok = yield ("until", lambda: (panel.property("natronPhotoLibraryRows") or 0) > rows_before and idle(), IMPORT_TIMEOUT_S)
            require(ok, "the raw image is imported (%r rows)" % panel.property("natronPhotoLibraryRows"))
            raw_row = next((r for r in range(model.rowCount())
                            if str(model.data(model.index(r, 0), FILE_NAME_ROLE)) == raw_name), -1)
            require(raw_row >= 0, "the grid lists the raw image")
            view.scrollTo(model.index(raw_row, 0))
            yield ("sleep", SETTLE_MS)
            rendered_before = rendered()
            view.doubleClicked.emit(model.index(raw_row, 0))
            ok = yield ("until", lambda: "%s - main - v001" % raw_name in gui.windowTitle(), RAW_TIMEOUT_S)
            require(ok, "the double-click opens the raw's main take (title %r)" % gui.windowTitle())
            start = time.time()
            view.scrollTo(model.index(raw_row, 0))
            view.viewport().update()
            ok = yield ("until", lambda: rendered() > rendered_before, RAW_TIMEOUT_S)
            raw_s = time.time() - start
            report("NOTE raw take thumbnail %.1f s after the take opened" % raw_s)
            check(ok, "the raw take's tile renders (%d failed)" % failed())
            check(raw_s <= RAW_TILE_BOUND_S, "the raw take's tile renders within %.0f s (%.1f s)" % (RAW_TILE_BOUND_S, raw_s))
            check(failed() == 0, "the raw take did not fail to render (%d)" % failed())
            ok = yield ("until", lambda: remaining() == 0 and idle(), FILL_TIMEOUT_S)
            check(ok, "the Library is idle after the raw take (%r)" % status.text())
        else:
            report("NOTE skipped the raw take thumbnail: %s is not checked out" % fixture)

        gt.section("quitting leaves no child behind")
        # The viewer section edited the project after its last save, and quitting with unsaved
        # changes asks whether to save them in a modal dialog nobody answers.
        require(app.saveProjectAs(os.path.join(gt.OUT, "photo_library_background_thumbnails_quit.ntpz")),
                "save the project, so quitting asks nothing")
        regenerate.trigger()
        ok = yield ("until", lambda: find_worker() is not None, FILL_START_TIMEOUT_S)
        require(ok, "Regenerate starts the child again (%r)" % status.text())
        quitting_worker = find_worker()[0]
        faulthandler.cancel_dump_traceback_later()

        def after_quit_handlers():
            # Connected after the renderer's handler, so it runs after the kill; a killed process
            # still takes a moment to end, and the event loop is not coming back to wait in.
            deadline = time.time() + WORKER_GONE_TIMEOUT_S
            left = live_workers([quitting_worker])
            while left and time.time() < deadline:
                time.sleep(0.05)
                left = live_workers([quitting_worker])
            check(not left, "no thumbnail child is left once the application quits (worker %d, left %r)"
                  % (quitting_worker, left))
            gt.finish()

        def quit_refused():
            modal = QApplication.activeModalWidget()
            check(False, "the application quits within %d ms (modal dialog %r)"
                  % (QUIT_TIMEOUT_MS, modal.windowTitle() if modal is not None else None))
            gt.finish()

        # quit() only returns once its close events are handled, so a dialog that holds it up would
        # also hold up any later step; a timer still fires inside that dialog's event loop.
        refused_timer = QTimer()
        refused_timer.setSingleShot(True)
        refused_timer.timeout.connect(quit_refused)
        refused_timer.start(QUIT_TIMEOUT_MS)
        QApplication.instance().aboutToQuit.connect(refused_timer.stop)
        QApplication.instance().aboutToQuit.connect(after_quit_handlers)
        QApplication.quit()
        # Ending the steps would finish the run before the application gets to quit.
        yield ("sleep", 2 * QUIT_TIMEOUT_MS)

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
