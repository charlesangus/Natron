"""Checks the Library panel and its catalog File menu actions.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_panel.py

Asserts:
  - the File menu has the catalog actions, with Import Photos, Rescan, Find Missing Folder and the
    metadata actions disabled while no catalog is open;
  - New Catalog, answered through its file dialog, creates the catalog, shows the Library panel and
    enables Import Photos and Rescan;
  - Import Photos, answered through its dialog with a folder of 20 synthetic images, fills the grid
    with 20 tiles and the folder tree lists the folder under All Photos;
  - Rescan after a 21st image is added to the folder shows 21 tiles;
  - the catalog is in Open Recent Catalog.

Shot: photo-library-panel.png (the Library panel docked with 20 tiles).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 150
IMAGE_COUNT = 20

try:
    import NatronGui
    from PySide6.QtCore import QTimer
    from PySide6.QtGui import QAction, QColor, QImage
    from PySide6.QtWidgets import (QApplication, QDialog, QFileDialog, QGraphicsView, QListView,
                                   QListWidget, QMenu, QTreeView, QWidget)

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
        for a in gui.findChildren(QAction):
            if a.text().replace("&", "") == text:
                return a
        return None

    def answer_dialog(dialog_type, object_name, fill):
        def find():
            for w in QApplication.topLevelWidgets():
                if isinstance(w, dialog_type) and w.isVisible() and w.objectName() == object_name:
                    fill(w)
                    w.accept()
                    return
            QTimer.singleShot(100, find)
        QTimer.singleShot(300, find)

    def write_images(folder, count):
        os.makedirs(folder, exist_ok=True)
        for i in range(count):
            name = os.path.join(folder, "img_%03d.jpg" % i)
            if os.path.exists(name):
                continue
            image = QImage(96, 64, QImage.Format_RGB32)
            image.fill(QColor.fromHsv((i * 17) % 360, 160, 220))
            require(image.save(name, "JPEG"), "write " + name)

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_panel")
        photos = os.path.join(root, "photos")
        write_images(photos, IMAGE_COUNT)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        actions = dict((t, action_named(gui, t)) for t in (
            "New Catalog...", "Open Catalog...", "Import Photos...", "Rescan",
            "Find Missing Folder...", "Save Metadata to File", "Read Metadata from File"))
        require(all(a is not None for a in actions.values()), "the File menu has the catalog actions",
                str([t for t, a in actions.items() if a is None]))
        panel = gui.findChild(QWidget, "photoLibraryPanel")
        require(panel is not None, "the Library panel exists")

        gt.section("no catalog")
        check(actions["New Catalog..."].isEnabled() and actions["Open Catalog..."].isEnabled(),
              "New and Open Catalog are enabled")
        for t in ("Import Photos...", "Rescan", "Find Missing Folder...", "Save Metadata to File",
                  "Read Metadata from File"):
            check(not actions[t].isEnabled(), t + " is disabled")
        check(panel.findChild(QWidget, "photoLibraryNewButton") is not None
              and panel.findChild(QWidget, "photoLibraryOpenButton") is not None,
              "the panel offers New and Open Catalog buttons")

        gt.section("new catalog")
        def pick_catalog(dialog):
            dialog.selectFile(catalog_path)
        answer_dialog(QFileDialog, "PhotoCatalogDialog", pick_catalog)
        actions["New Catalog..."].trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(catalog_path), "the catalog file was created")
        check(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the panel reports the catalog")
        check(panel.isVisible(), "the Library panel is shown")
        check(actions["Import Photos..."].isEnabled() and actions["Rescan"].isEnabled(),
              "Import Photos and Rescan are enabled")

        gt.section("import")
        def pick_sources(dialog):
            dialog.findChild(QListWidget, "photoImportSources").addItem(photos)
        answer_dialog(QDialog, "PhotoImportDialog", pick_sources)
        actions["Import Photos..."].trigger()
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy"), 60.0)
        view = panel.findChild(QListView, "photoLibraryView")
        check(ok, "the grid reaches %d rows (%r)" % (IMAGE_COUNT, panel.property("natronPhotoLibraryRows")))
        check(view is not None and view.model().rowCount() == IMAGE_COUNT, "the grid shows 20 tiles")
        check(view.isVisible(), "the grid is visible")
        check(not panel.findChild(QWidget, "photoLibraryProgress").isVisible(), "the progress bar is hidden again")
        report("NOTE import: %s" % panel.property("natronPhotoLibraryMessage"))

        tree = panel.findChild(QTreeView, "photoLibraryFolders")
        tree_model = tree.model()
        top = tree_model.index(0, 0)
        check(tree_model.data(top) == "All Photos" and tree_model.rowCount(top) == 1,
              "the folder tree lists the imported folder under All Photos")
        child = tree_model.index(0, 0, top)
        tree.setCurrentIndex(child)
        yield ("sleep", SETTLE_MS)
        check(view.model().rowCount() == IMAGE_COUNT, "selecting the folder keeps its 20 tiles")
        tree.setCurrentIndex(top)

        yield ("sleep", 2000)
        gt.shot("photo-library-panel.png")

        gt.section("rescan")
        write_images(photos, IMAGE_COUNT + 1)
        actions["Rescan"].trigger()
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT + 1
                    and not panel.property("natronPhotoLibraryBusy"), 60.0)
        check(ok, "a rescan adds the new image (%r rows)" % panel.property("natronPhotoLibraryRows"))

        gt.section("recent catalogs")
        recent = None
        for m in gui.findChildren(QMenu):
            if m.title().replace("&", "") == "Open Recent Catalog":
                recent = m
        require(recent is not None, "the File menu has Open Recent Catalog")
        recent.aboutToShow.emit()
        check(catalog_path in [a.text() for a in recent.actions()], "the catalog is in Open Recent Catalog")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
