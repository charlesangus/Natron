"""Checks the Library panel and its menu of catalog actions.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_panel.py

Asserts:
  - the File menu holds no Library action; the panel's Library menu button holds them all, with
    Import Photos, Rescan, Find Missing Folder and the metadata actions disabled while no catalog is
    open;
  - New Catalog, answered through its file dialog, creates the catalog, shows the Library panel and
    enables Import Photos and Rescan;
  - Import Photos, answered through its dialog with a folder of 20 synthetic images, fills the grid
    with 20 tiles and the folder tree lists the folder under All Photos;
  - Rescan after a 21st image is added to the folder shows 21 tiles;
  - the catalog is in Open Recent Catalog;
  - expanding and collapsing the take stack of a tile cut off at the viewport's top leaves the tile,
    and the scroll position, where they were.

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
STACK_IMAGE = "img_010.jpg"
CUT_OFF_PX = 40

ROLE_BASE = 0x0100 + 1
(IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT) = range(ROLE_BASE, ROLE_BASE + 11)
LIBRARY_ACTIONS = ("New Catalog...", "Open Catalog...", "Open Recent Catalog", "Import Photos...", "Rescan",
                   "Find Missing Folder...", "Save Metadata to File", "Read Metadata from File", "Copy Metadata",
                   "Paste Metadata...", "Sync Metadata...", "Export...", "Open Take", "New Take...",
                   "Copy Develop", "Paste Develop", "Undo Paste Develop")

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, Qt, QTimer
    from PySide6.QtGui import QColor, QImage, QKeyEvent
    from PySide6.QtWidgets import (QApplication, QDialog, QFileDialog, QGraphicsView, QListView,
                                   QListWidget, QMenu, QSlider, QToolButton, QTreeView, QWidget)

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

        panel = gui.findChild(QWidget, "photoLibraryPanel")
        require(panel is not None, "the Library panel exists")

        gt.section("menus")
        def menu_texts(menu):
            return [a.text().replace("&", "").split("\t")[0] for a in menu.actions()]
        file_menus = [m for m in gui.findChildren(QMenu) if m.title().replace("&", "") == "File"]
        require(len(file_menus) > 0, "the main window has a File menu")
        in_file = [t for t in menu_texts(file_menus[0]) if t in LIBRARY_ACTIONS]
        check(not in_file, "the File menu holds no Library action (%r)" % in_file)
        button = panel.findChild(QToolButton, "photoLibraryMenuButton")
        library_menu = panel.findChild(QMenu, "photoLibraryMenu")
        require(button is not None and library_menu is not None, "the panel has a Library menu button")
        check(button.menu() is not None and button.menu().objectName() == "photoLibraryMenu",
              "the button opens the Library menu")
        missing = [t for t in LIBRARY_ACTIONS if t not in menu_texts(library_menu)]
        check(not missing, "the Library menu holds every Library action (missing %r)" % missing)

        actions = {}
        for a in library_menu.actions():
            actions[a.text().replace("&", "").split("\t")[0]] = a
        require(all(t in actions for t in (
            "New Catalog...", "Open Catalog...", "Import Photos...", "Rescan",
            "Find Missing Folder...", "Save Metadata to File", "Read Metadata from File")),
            "the Library menu has the catalog actions")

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
        yield from gt.run_modal(actions["New Catalog..."], "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(catalog_path), "the catalog file was created")
        check(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the panel reports the catalog")
        check(panel.isVisible(), "the Library panel is shown")
        check(button.isVisible(), "the Library menu button is shown")
        check(actions["Import Photos..."].isEnabled() and actions["Rescan"].isEnabled(),
              "Import Photos and Rescan are enabled")

        gt.section("import")
        def pick_sources(dialog):
            dialog.findChild(QListWidget, "photoImportSources").addItem(photos)
        yield from gt.run_modal(actions["Import Photos..."], "PhotoImportDialog", pick_sources)
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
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
        # The grid loads off the GUI thread, so wait for the folder's load to land.
        yield ("sleep", SETTLE_MS)
        yield ("until", lambda: not panel.property("natronPhotoLibraryLoading"), 10.0)
        check(view.model().rowCount() == IMAGE_COUNT, "selecting the folder keeps its 20 tiles")
        tree.setCurrentIndex(top)

        yield ("sleep", 2000)
        gt.shot("photo-library-panel.png")

        gt.section("rescan")
        write_images(photos, IMAGE_COUNT + 1)
        actions["Rescan"].trigger()
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT + 1
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        check(ok, "a rescan adds the new image (%r rows)" % panel.property("natronPhotoLibraryRows"))

        gt.section("recent catalogs")
        recent = None
        for m in library_menu.findChildren(QMenu):
            if m.title().replace("&", "") == "Open Recent Catalog":
                recent = m
        require(recent is not None, "the Library menu has Open Recent Catalog")
        recent.aboutToShow.emit()
        check(catalog_path in [a.text() for a in recent.actions()], "the catalog is in Open Recent Catalog")

        gt.section("take stack keeps its place")
        for take_file in (STACK_IMAGE + ".v001.ntpz", STACK_IMAGE + ".bw.v001.ntpz"):
            open(os.path.join(photos, take_file), "w").close()
        model = view.model()

        def stack_row():
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == STACK_IMAGE and model.data(i, TAKE_ID) == -1:
                    return r
            return -1

        actions["Rescan"].trigger()
        ok = yield ("until", lambda: stack_row() >= 0 and model.data(model.index(stack_row(), 0), TAKE_COUNT) == 2
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        require(ok, "%s has two takes after a rescan" % STACK_IMAGE)
        rows = model.rowCount()
        size = panel.findChild(QSlider, "photoLibraryTileSize")
        old_size = size.value()
        size.setValue(size.maximum())
        yield ("sleep", SETTLE_MS)
        bar = view.verticalScrollBar()
        view.selectionModel().setCurrentIndex(model.index(stack_row(), 0), QItemSelectionModel.ClearAndSelect)
        yield ("sleep", SETTLE_MS)

        def cut_off_and_toggle(label, expected_rows):
            bar.setValue(bar.value() + view.visualRect(model.index(stack_row(), 0)).top() + CUT_OFF_PX)
            yield ("sleep", SETTLE_MS)
            top = view.visualRect(model.index(stack_row(), 0)).top()
            value = bar.value()
            check(top < 0, "%s: the tile starts cut off at the viewport's top (top %d)" % (label, top))
            view.setFocus()
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, Qt.Key_Space, Qt.NoModifier))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, Qt.Key_Space, Qt.NoModifier))
            ok = yield ("until", lambda: model.rowCount() == expected_rows, 10.0)
            check(ok, "%s: the grid shows %d rows (%d)" % (label, expected_rows, model.rowCount()))
            yield ("sleep", SETTLE_MS)
            after_top = view.visualRect(model.index(stack_row(), 0)).top()
            check(abs(after_top - top) <= 1, "%s: the tile stays where it was (top %d, was %d)" % (label, after_top, top))
            check(bar.value() == value, "%s: the scroll position is unchanged (%d, was %d)" % (label, bar.value(), value))

        require(bar.maximum() > 0, "the grid scrolls at the largest tile size (max %d)" % bar.maximum())
        yield from cut_off_and_toggle("expand", rows + 2)
        yield from cut_off_and_toggle("collapse", rows)
        size.setValue(old_size)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
