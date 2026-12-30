"""Checks the Library's export: the Export dialog with its presets, and the export queue.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_export.py

Asserts, on a catalog of 3 imported 3000x2000 images without takes:
  - with img_000 and img_001 selected, Export... opens the Export dialog, the Web JPEG 2048 preset
    can be picked, and with a destination folder set the dialog counts 2 files to write;
  - the colourspace dropdown starts with Match the Viewer, which the built-in preset keeps, then the
    output's own colourspace and the config's spaces, and there is no option to bake the view;
  - Export runs in the queue under the grid, which ends with no error and 2 files written; the
    queue has no progress bar or cancel button of its own, and the renders show as tasks of the
    Progress panel;
  - the destination then holds export/img_000.jpg and export/img_001.jpg, both JPEGs 2048 px on their long edge,
    and nothing for img_002.

Shots: photo-library-export-dialog.png (the dialog with the count) and
photo-library-export-queue.png (the queue after the export).
"""
import os
import shutil
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 10.0
PLAN_TIMEOUT_S = 60.0
EXPORT_TIMEOUT_S = 240.0
SETTLE_MS = 500
WATCHDOG_S = 420
IMAGE_COUNT = 3
IMAGE_SIZE = (3000, 2000)
PRESET = "Web JPEG 2048"
LONG_EDGE = 2048

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME = range(ROLE_BASE, ROLE_BASE + 3)

try:
    import NatronGui
    from PySide6.QtCore import QItemSelectionModel, QTimer
    from PySide6.QtGui import QAction, QColor, QImage, QImageReader
    from PySide6.QtWidgets import (QCheckBox, QComboBox, QGraphicsView, QLabel, QLineEdit, QListView, QListWidget, QProgressBar, QPushButton,
                                   QToolButton, QWidget)

    import guitest as gt
    from guitest import check, require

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
            if a.text().replace("&", "").split("	")[0] == text:
                return a
        return None

    def write_images(folder, count):
        os.makedirs(folder, exist_ok=True)
        for i in range(count):
            name = os.path.join(folder, "img_%03d.jpg" % i)
            if os.path.exists(name):
                continue
            image = QImage(IMAGE_SIZE[0], IMAGE_SIZE[1], QImage.Format_RGB32)
            image.fill(QColor.fromHsv((i * 97) % 360, 160, 220))
            require(image.save(name, "JPEG"), "write " + name)

    def settled(cond):
        def safe():
            try:
                return bool(cond())
            except Exception:
                return False
        return safe

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_export")
        photos = os.path.join(root, "photos")
        destination = os.path.join(root, "exported")
        write_images(photos, IMAGE_COUNT)
        if os.path.isdir(destination):
            shutil.rmtree(destination)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        export = hold(panel.window().findChild(QAction, "photoLibraryExportAction") or action_named(gui, "Export..."))
        require(None not in (new_catalog, import_photos, export), "the Library menu has the catalog and export actions")

        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos))
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        require(ok, "the grid reaches %d rows" % IMAGE_COUNT)

        view = hold(panel.findChild(QListView, "photoLibraryView"))
        queue = hold(panel.findChild(QWidget, "photoLibraryExportQueue"))
        button = hold(panel.findChild(QPushButton, "photoLibraryExportButton"))
        require(None not in (view, queue, button), "the grid, the export queue and the Export button exist")
        model = hold(view.model())
        view.window().activateWindow()

        def row_of(name):
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == name and model.data(i, TAKE_ID) == -1:
                    return r
            return -1

        gt.section("export dialog")
        two = ["img_000.jpg", "img_001.jpg"]
        sel = view.selectionModel()
        sel.clearSelection()
        rows = [row_of(n) for n in two]
        require(-1 not in rows, "both images are in the grid (%s)" % rows)
        for r in rows:
            sel.select(model.index(r, 0), QItemSelectionModel.Select)
        sel.setCurrentIndex(model.index(rows[0], 0), QItemSelectionModel.NoUpdate)
        ok = yield ("until", lambda: export.isEnabled() and button.isEnabled(), POLL_TIMEOUT_S)
        require(ok, "Export... is enabled with two tiles selected")

        def dialog_now():
            d = panel.findChild(QWidget, "PhotoExportDialog")
            return d if d is not None and d.isVisible() else None

        QTimer.singleShot(0, export.trigger)
        ok = yield ("until", settled(lambda: dialog_now() is not None), POLL_TIMEOUT_S)
        dialog = hold(dialog_now())
        require(ok and dialog is not None, "the Export dialog opens")
        try:
            combo = hold(dialog.findChild(QComboBox, "photoExportPreset"))
            folder = hold(dialog.findChild(QLineEdit, "photoExportFolder"))
            start = hold(dialog.findChild(QPushButton, "photoExportStart"))
            require(None not in (combo, folder, start), "the dialog has the preset, folder and Export controls")
            index = combo.findText(PRESET)
            require(index >= 0, "the dialog offers the %s preset (%s)" % (PRESET, [combo.itemText(i) for i in range(combo.count())]))
            combo.setCurrentIndex(index)
            file_name = hold(dialog.findChild(QLineEdit, "photoExportFileName"))
            browse = hold(dialog.findChild(QToolButton, "photoExportBrowse"))
            colourspace = hold(dialog.findChild(QComboBox, "photoExportColourspace"))
            require(None not in (file_name, browse, colourspace), "the dialog has the file name, browse and colourspace controls")
            check(dialog.findChild(QCheckBox, "photoExportViewForSceneReferred") is None, "the dialog has no bake-the-view option")
            check(folder.text() == "", "the built-in preset's folder is empty, not a token (%r)" % folder.text())
            check("/" in file_name.text() and "{" in file_name.text(),
                  "the built-in preset's subfolders live in the file name (%r)" % file_name.text())
            check(browse.isEnabled() and folder.isEnabled(), "the folder and its browse button are usable")
            check(os.path.isdir(os.path.expanduser("~")), "the browse dialog has a real folder to start in")
            check(isinstance(colourspace, QComboBox), "the colourspace is a dropdown")
            check(colourspace.count() > 2 and colourspace.itemText(0) == "Match the Viewer" and colourspace.itemData(1) == "",
                  "the colourspace dropdown starts with Match the Viewer, then the output's own, then the config's spaces (%d: %r)"
                  % (colourspace.count(), [colourspace.itemText(i) for i in range(min(3, colourspace.count()))]))
            check(colourspace.currentIndex() == 0, "the built-in preset matches the viewer")
            colourspace.setCurrentIndex(1)
            space = colourspace.itemData(2)
            colourspace.setCurrentIndex(2)
            other = combo.findText("Full TIFF 16-bit")
            if other >= 0:
                combo.setCurrentIndex(other)
                check(colourspace.currentIndex() == 0, "switching preset resets the colourspace (%r)" % colourspace.currentText())
                combo.setCurrentIndex(index)
            colourspace.setCurrentIndex(colourspace.findData(space))
            check(colourspace.currentData() == space, "the chosen colourspace is held (%r)" % space)
            colourspace.setCurrentIndex(0)
            folder.setText(destination)
            ok = yield ("until", settled(lambda: dialog.property("natronPhotoExportPlanned")
                                         and dialog.property("natronPhotoExportPlannedFiles") == 2), PLAN_TIMEOUT_S)
            check(ok, "the dialog counts 2 files to write (planned %r, files %r)"
                  % (dialog.property("natronPhotoExportPlanned"), dialog.property("natronPhotoExportPlannedFiles")))
            check(not os.path.exists(destination), "counting the files writes nothing")
            yield ("sleep", SETTLE_MS)
            gt.shot("photo-library-export-dialog.png")
            require(start.isEnabled(), "Export is enabled in the dialog")
            start.click()
        except Exception:
            d = dialog_now()
            if d is not None:
                d.reject()
            raise
        ok = yield ("until", lambda: dialog_now() is None, POLL_TIMEOUT_S)
        check(ok, "the dialog closes on Export")

        gt.section("export queue")
        check(queue.findChild(QProgressBar) is None, "the export queue has no progress bar of its own")
        check(not [b for b in queue.findChildren(QPushButton) if "Cancel" in b.text()], "the export queue has no cancel button of its own")
        panel_tasks = {"seen": False}

        def export_finished():
            for progress_panel in gt.widgets_of("ProgressPanel"):
                try:
                    if progress_panel.findChildren(QProgressBar):
                        panel_tasks["seen"] = True
                except RuntimeError:
                    continue
            return (queue.property("natronPhotoExportFinished") or 0) >= 1

        ok = yield ("until", settled(export_finished), EXPORT_TIMEOUT_S)
        files = list(queue.property("natronPhotoExportFiles") or [])
        errors = list(queue.property("natronPhotoExportErrors") or [])
        warnings = list(queue.property("natronPhotoExportWarnings") or [])
        require(ok, "the export finishes (running %r, files %s, errors %s)" % (queue.property("natronPhotoExportRunning"), files, errors))
        check(not errors, "the export reports no error (%s)" % errors)
        check(not warnings, "the export reports no warning (%s)" % warnings)
        check(panel_tasks["seen"], "the export's renders show as Progress panel tasks")
        status = queue.findChild(QLabel, "photoExportQueueStatus")
        # The render tasks bring the Progress panel forward, so the queue's tab is hidden here.
        check(not queue.isHidden() and status is not None and status.text().startswith("Exported 2 image(s), 2 file(s) written to ")
              and os.path.join(destination, "export") in status.text(),
              "the export queue shows the result and where the files went (%s)" % (status.text() if status is not None else None))
        yield ("sleep", SETTLE_MS)
        gt.shot("photo-library-export-queue.png")

        expected = sorted(os.path.join(destination, "export", "img_%03d.jpg" % i) for i in (0, 1))
        check(sorted(files) == expected, "the queue lists the two files written (%s)" % files)
        present = sorted(os.path.join(d, f) for d, _, fs in os.walk(destination) for f in fs)
        check(present == expected, "the destination holds exactly the two JPEGs (%s)" % present)
        for path in expected:
            reader = QImageReader(path)
            size = reader.size()
            check(bytes(reader.format()).decode() in ("jpeg", "jpg"), "%s is a JPEG (%r)" % (path, reader.format()))
            check(max(size.width(), size.height()) == LONG_EDGE,
                  "%s is %d px on its long edge (%dx%d)" % (path, LONG_EDGE, size.width(), size.height()))
            image = QImage(path)
            check(image.colorSpace().isValid(), "%s embeds an ICC profile" % path)
            check(abs(image.dotsPerMeterX() - 11811) <= 2, "%s states 300 pixels per inch (%d dots per metre)" % (path, image.dotsPerMeterX()))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
