"""Checks the photo take File menu actions.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_take_menu.py

Asserts:
  - an untitled project shows neither Version Up nor Save As Take;
  - a project saved as "<image>.v001.ntpz" beside an image (a dotted image name) is a take: both actions
    appear enabled and the window title names the image, the take and the version;
  - Version Up writes v002, then skips an existing v003 and writes v004, the title following;
  - Save As Take, answered through its name dialog, writes "<image>.bw.v001.ntpz" and the title follows;
  - Save writes the current version file again;
  - a project saved under a plain name shows neither action again;
  - double-clicking a Library tile whose image has no take creates its main take's v001 and opens it
    in the same window: one app instance, the Library pane still shown and the title on the take.

Shot: photo-take-menu.png (the File menu open on a take).
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 210

VERSION_UP = "Version Up"
SAVE_AS_TAKE = "Save As Take..."
SAVE = "Save Project"

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QTimer
    from PySide6.QtGui import QAction, QColor, QImage
    from PySide6.QtWidgets import (QApplication, QGraphicsView, QInputDialog, QListView, QListWidget, QMenu,
                                   QMessageBox, QWidget)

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
        library = gui.findChild(QMenu, "photoLibraryMenu")
        candidates = (list(library.actions()) if library is not None else []) + list(gui.findChildren(QAction))
        for a in candidates:
            if a.text().replace("&", "").split("\t")[0] == text:
                return a
        return None

    def answer_name_dialog(name):
        def fill():
            for w in QApplication.topLevelWidgets():
                if isinstance(w, QInputDialog) and w.isVisible() and w.objectName() == "SaveAsTakeDialog":
                    w.setTextValue(name)
                    w.accept()
                    return
            QTimer.singleShot(100, fill)
        QTimer.singleShot(300, fill)

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        folder = os.path.join(gt.OUT, "photo_take_menu")
        os.makedirs(folder, exist_ok=True)
        image = os.path.join(folder, "a.b.png")
        QImage(8, 8, QImage.Format_RGB32).save(image)

        def take_file(take, version):
            return image + "." + (take + "." if take else "") + "v%03d.ntpz" % version

        version_up = action_named(gui, VERSION_UP)
        save_as_take = action_named(gui, SAVE_AS_TAKE)
        save = action_named(gui, SAVE)
        require(version_up is not None and save_as_take is not None and save is not None,
                "the File menu has Version Up, Save As Take and Save")

        gt.section("untitled project")
        check(not version_up.isVisible() and not version_up.isEnabled(), "Version Up is hidden and disabled")
        check(not save_as_take.isVisible() and not save_as_take.isEnabled(), "Save As Take is hidden and disabled")

        gt.section("take project")
        require(app.createNode("Dot") is not None, "create a node so the project is not empty")
        require(app.saveProjectAs(take_file("", 1)), "save the project as the main take's first version")
        yield ("sleep", SETTLE_MS)
        check(version_up.isVisible() and version_up.isEnabled(), "Version Up is shown and enabled")
        check(save_as_take.isVisible() and save_as_take.isEnabled(), "Save As Take is shown and enabled")
        title = gui.windowTitle()
        check("a.b.png" in title and "main" in title and "v001" in title,
              "the title names the image, take and version: %r" % title)

        menu_bar_menus = [m for m in gui.findChildren(QMenu) if m.title().replace("&", "") == "File"]
        if menu_bar_menus:
            menu_bar_menus[0].popup(gui.mapToGlobal(gui.rect().topLeft()))
            yield ("sleep", SETTLE_MS)
            gt.shot("photo-take-menu.png")
            menu_bar_menus[0].close()
            popup = QApplication.activePopupWidget()
            if isinstance(popup, QMenu):
                popup.close()
            yield ("sleep", SETTLE_MS)

        gt.section("version up")
        version_up.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("", 2)), "Version Up wrote v002")
        check("v002" in gui.windowTitle(), "the title shows v002: %r" % gui.windowTitle())
        open(take_file("", 3), "w").close()
        version_up.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("", 4)), "Version Up skipped the existing v003 and wrote v004")
        check("v004" in gui.windowTitle(), "the title shows v004: %r" % gui.windowTitle())

        gt.section("save")
        before = os.path.getmtime(take_file("", 4))
        time.sleep(1.1)
        app.createNode("Dot")
        save.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.getmtime(take_file("", 4)) > before, "Save rewrote v004")
        check(not os.path.exists(take_file("", 5)), "Save wrote no new version")

        gt.section("save as take")
        answer_name_dialog("bw")
        save_as_take.trigger()
        yield ("sleep", SETTLE_MS)
        check(os.path.exists(take_file("bw", 1)), "Save As Take wrote the bw take's v001")
        title = gui.windowTitle()
        check("bw" in title and "v001" in title, "the title shows the bw take at v001: %r" % title)

        gt.section("plain project")
        require(app.saveProjectAs(os.path.join(folder, "plain.ntpz")), "save the project under a plain name")
        yield ("sleep", SETTLE_MS)
        check(not version_up.isVisible() and not version_up.isEnabled(), "Version Up is hidden again")
        check(not save_as_take.isVisible() and not save_as_take.isEnabled(), "Save As Take is hidden again")

        gt.section("double-click without a take")
        photos = os.path.join(folder, "library")
        os.makedirs(photos, exist_ok=True)
        photo = os.path.join(photos, "img_000.jpg")
        image = QImage(96, 64, QImage.Format_RGB32)
        image.fill(QColor.fromHsv(200, 160, 220))
        require(image.save(photo, "JPEG"), "write " + photo)
        main_take = photo + ".v001.ntpz"
        if os.path.exists(main_take):
            os.remove(main_take)
        catalog_path = os.path.join(folder, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        panel = gui.findChild(QWidget, "photoLibraryPanel")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        require(panel is not None and new_catalog is not None and import_photos is not None,
                "the Library panel and its catalog actions exist")
        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos))
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == 1
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        require(ok, "the grid shows the imported image")
        view = panel.findChild(QListView, "photoLibraryView")
        require(view is not None and panel.isVisible(), "the Library grid is shown")

        def discard_save_prompt():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and "Save changes" in box.text():
                discard = box.button(QMessageBox.StandardButton.Discard)
                if discard is not None:
                    discard.click()

        discard_timer = QTimer()
        discard_timer.timeout.connect(discard_save_prompt)
        discard_timer.start(200)
        instances = NatronEngine.natron.getNumInstances()
        view.doubleClicked.emit(view.model().index(0, 0))
        ok = yield ("until", lambda: "img_000.jpg - main - v001" in gui.windowTitle(), 30.0)
        discard_timer.stop()
        check(ok, "the double-click opens the new main take v001 (title %r; status %r)"
              % (gui.windowTitle(), panel.property("natronPhotoLibraryMessage")))
        check(os.path.exists(main_take), "the main take's v001 is on disk")
        yield ("sleep", SETTLE_MS)
        check(NatronEngine.natron.getNumInstances() == instances == 1,
              "the take opens in the same app instance (%d, was %d)" % (NatronEngine.natron.getNumInstances(), instances))
        check(len(gui_widgets()) == 1, "one main window is shown (%d)" % len(gui_widgets()))
        check(panel.isVisible() and view.isVisible(), "the Library pane is still shown")
        check(panel.property("natronPhotoLibraryCatalog") == catalog_path, "the Library keeps its catalog")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
