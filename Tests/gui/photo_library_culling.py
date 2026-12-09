"""Checks keyboard culling and take stacks in the Library panel.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_culling.py

Asserts, on a catalog of 6 imported images where the first also has the takes main and bw:
  - 4 on three selected tiles rates all three 4 and no other tile; X rejects them, P picks them, U
    clears the pick; 7 sets the yellow label;
  - with Auto-advance checked a rating moves the current tile to the next one, unchecked it stays;
  - Space on the image with takes expands it into two take tiles (main and bw) and Space again
    collapses it; clicking the take badge does the same;
  - 5 on the bw take tile rates that take only: the main take and the image keep their rating;
  - New Take on an image without takes, answered with an empty name, opens its main take v001 as the
    project (the window title names it); Version Up then records v002 in the catalog through the
    window's photo catalog, so the take tile reports version 2;
  - with a stray v003 written beside the image behind the catalog's back, double-clicking the take
    tile opens the version the catalog records, v002.

Shot: photo-library-culling.png (the stack expanded, three tiles rated).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 240
IMAGE_COUNT = 6

ROLE_BASE = 0x0100 + 1
(IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT, TAKE_NAME,
 _THUMB_ERROR, TAKE_VERSION) = range(ROLE_BASE, ROLE_BASE + 14)
YELLOW = 2

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import (QApplication, QDialog, QFileDialog, QGraphicsView, QListView,
                                   QLineEdit, QListWidget, QMenu, QMessageBox, QWidget)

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

        root = os.path.join(gt.OUT, "photo_library_culling")
        photos = os.path.join(root, "photos")
        write_images(photos, IMAGE_COUNT)
        for take_file in ("img_000.jpg.v001.ntpz", "img_000.jpg.bw.v001.ntpz"):
            open(os.path.join(photos, take_file), "w").close()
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

        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos))
        ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT
                    and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        require(ok, "the grid reaches %d rows" % IMAGE_COUNT)

        view = panel.findChild(QListView, "photoLibraryView")
        auto = panel.findChild(QWidget, "photoLibraryAutoAdvance")
        require(view is not None and auto is not None, "the grid and the Auto-advance box exist")
        model = view.model()
        check(not auto.isChecked(), "Auto-advance is off by default")
        view.window().activateWindow()
        view.setFocus()

        def row_of(name, take=-1):
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == name and model.data(i, TAKE_ID) == take:
                    return r
            return -1

        def value(row, role):
            return model.data(model.index(row, 0), role)

        def select(rows):
            sel = view.selectionModel()
            sel.clearSelection()
            for r in rows:
                sel.select(model.index(r, 0), QItemSelectionModel.Select)
            sel.setCurrentIndex(model.index(rows[0], 0), QItemSelectionModel.NoUpdate)

        def press(key):
            view.setFocus()
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier))

        gt.section("rescan adds the takes")
        write_images(photos, IMAGE_COUNT)
        action_named(gui, "Rescan").trigger()
        ok = yield ("until", lambda: value(0, TAKE_COUNT) == 2 and not panel.property("natronPhotoLibraryBusy")
                    and not panel.property("natronPhotoLibraryLoading"), 60.0)
        check(ok, "img_000 has two takes (%r)" % value(0, TAKE_COUNT))
        first = row_of("img_000.jpg")
        check(first >= 0 and model.rowCount() == IMAGE_COUNT, "one stack tile and no take tiles while collapsed")

        def settled(cond):
            def safe():
                try:
                    return bool(cond())
                except Exception:
                    return False
            return safe

        def expect(cond, label, observed, timeout=10.0):
            ok = yield ("until", settled(cond), timeout)
            check(ok, "%s (observed %s)" % (label, observed()))

        def ratings(rs):
            return [value(r, RATING) for r in rs]

        gt.section("culling the selection")
        names = ["img_001.jpg", "img_002.jpg", "img_003.jpg"]
        rows = [row_of(n) for n in names]
        other = row_of("img_004.jpg")
        require(min(rows) >= 0 and other >= 0, "the tiles are listed")
        select(rows)
        press(Qt.Key_4)
        yield from expect(lambda: ratings(rows) == [4, 4, 4], "4 rates the three selected tiles 4", lambda: ratings(rows))
        check(value(other, RATING) == 0 and value(first, RATING) == 0,
              "unselected tiles keep their rating (other %r, first %r)" % (value(other, RATING), value(first, RATING)))
        press(Qt.Key_X)
        yield from expect(lambda: [value(r, PICK) for r in rows] == [-1, -1, -1], "X rejects them", lambda: [value(r, PICK) for r in rows])
        press(Qt.Key_P)
        yield from expect(lambda: [value(r, PICK) for r in rows] == [1, 1, 1], "P picks them", lambda: [value(r, PICK) for r in rows])
        press(Qt.Key_U)
        yield from expect(lambda: [value(r, PICK) for r in rows] == [0, 0, 0], "U clears the pick", lambda: [value(r, PICK) for r in rows])
        press(Qt.Key_7)
        yield from expect(lambda: [value(r, LABEL) for r in rows] == [YELLOW] * 3, "7 sets the yellow label", lambda: [value(r, LABEL) for r in rows])
        check(value(other, LABEL) == 0, "7 leaves the unselected tile unlabelled (%r)" % value(other, LABEL))
        press(Qt.Key_0)
        yield from expect(lambda: ratings(rows) == [0, 0, 0], "0 clears the rating", lambda: ratings(rows))

        gt.section("auto-advance")
        select([other])
        press(Qt.Key_3)
        yield from expect(lambda: value(other, RATING) == 3, "3 rates the tile", lambda: value(other, RATING))
        yield ("sleep", SETTLE_MS)
        check(view.currentIndex().row() == other,
              "off: the current tile stays (current %d, expected %d)" % (view.currentIndex().row(), other))
        auto.setChecked(True)
        select([other])
        press(Qt.Key_2)
        yield from expect(lambda: value(other, RATING) == 2 and view.currentIndex().row() == other + 1,
                          "on: the current tile moves to the next (%d)" % (other + 1),
                          lambda: "rating %r, current %d" % (value(other, RATING), view.currentIndex().row()))
        auto.setChecked(False)

        gt.section("take stacks")
        select([first])
        press(Qt.Key_Space)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT + 2, "Space expands the stack to two take tiles",
                          lambda: "%d rows" % model.rowCount())
        bw_row = first + 2
        check(value(first + 1, TAKE_ID) >= 0 and value(bw_row, TAKE_ID) >= 0, "the take tiles follow the image tile")
        check(value(first + 1, TAKE_NAME) == "" and value(bw_row, TAKE_NAME) == "bw",
              "they are the main take (no name) and bw (%r, %r)" % (value(first + 1, TAKE_NAME), value(bw_row, TAKE_NAME)))
        select([bw_row])
        press(Qt.Key_5)
        yield from expect(lambda: value(bw_row, RATING) == 5, "5 rates the bw take", lambda: value(bw_row, RATING))
        check(value(first + 1, RATING) == 0 and value(first, RATING) == 0,
              "the main take and the image keep their rating (main %r, image %r)" % (value(first + 1, RATING), value(first, RATING)))
        press(Qt.Key_8)
        yield from expect(lambda: value(bw_row, LABEL) == 3, "8 labels the take green",
                          lambda: "take %r" % value(bw_row, LABEL))
        yield ("sleep", SETTLE_MS)
        check(value(first, LABEL) == 0, "8 does not label the image (%r)" % value(first, LABEL))
        yield ("sleep", 1500)
        gt.shot("photo-library-culling.png")
        select([bw_row])
        press(Qt.Key_Space)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT, "Space on a take tile collapses the stack",
                          lambda: "%d rows" % model.rowCount())

        rect = view.visualRect(model.index(first, 0))
        badge = QPointF(rect.left() + rect.width() - 21, rect.top() + 17)
        def click(point):
            event = QMouseEvent(QEvent.MouseButtonPress, point, view.viewport().mapToGlobal(point.toPoint()),
                                Qt.LeftButton, Qt.LeftButton, Qt.NoModifier)
            QApplication.sendEvent(view.viewport(), event)
        click(badge)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT + 2, "clicking the take badge expands the stack",
                          lambda: "%d rows" % model.rowCount())
        check(value(first + 2, RATING) == 5, "the bw take is still rated 5 (%r)" % value(first + 2, RATING))
        click(badge)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT, "clicking the badge again collapses it",
                          lambda: "%d rows" % model.rowCount())

        gt.section("new and open takes")

        def discard_save_prompt():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and "Save changes" in box.text():
                discard = box.button(QMessageBox.StandardButton.Discard)
                if discard is not None:
                    discard.click()

        discard_timer = QTimer()
        discard_timer.timeout.connect(discard_save_prompt)
        discard_timer.start(200)

        def title():
            return gui.windowTitle()

        new_take = action_named(gui, "New Take...")
        open_take = action_named(gui, "Open Take")
        require(new_take is not None and open_take is not None, "the Library menu has New Take and Open Take")
        target = row_of("img_002.jpg")
        require(target >= 0 and value(target, TAKE_COUNT) == 0, "img_002 has no take yet")
        select([target])
        yield ("sleep", SETTLE_MS)
        yield from gt.run_modal(new_take, "PhotoNewTakeDialog",
                                lambda d: d.findChild(QLineEdit, "PhotoNewTakeName").setText(""))
        yield from expect(lambda: "img_002.jpg - main - v001" in title(), "New Take opens the main take v001", title, 30.0)
        check(os.path.exists(os.path.join(photos, "img_002.jpg.v001.ntpz")), "the take's v001 is on disk")

        version_up = action_named(gui, "Version Up")
        require(version_up is not None, "the File menu has Version Up")
        version_up.trigger()
        yield from expect(lambda: "img_002.jpg - main - v002" in title(), "Version Up moves to v002", title, 30.0)
        yield from expect(lambda: value(row_of("img_002.jpg"), TAKE_COUNT) == 1, "the image shows its take",
                          lambda: value(row_of("img_002.jpg"), TAKE_COUNT))
        target = row_of("img_002.jpg")
        select([target])
        press(Qt.Key_Space)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT + 1, "the stack expands to its take",
                          lambda: "%d rows" % model.rowCount())
        take_row = target + 1
        yield from expect(lambda: value(take_row, TAKE_VERSION) == 2, "the catalog records v002 for the take",
                          lambda: value(take_row, TAKE_VERSION))

        open(os.path.join(photos, "img_002.jpg.v003.ntpz"), "w").close()
        require(app.resetProject(), "reset the project so the take is opened afresh")
        yield from expect(lambda: "img_002.jpg" not in title(), "the reset project is no take", title)
        select([take_row])
        yield ("sleep", SETTLE_MS)
        view.doubleClicked.emit(model.index(take_row, 0))
        yield ("sleep", SETTLE_MS)
        # The open path's early returns leave only a status-line message, so the failure must show it.
        yield from expect(lambda: "img_002.jpg - main - v002" in title() and value(take_row, TAKE_VERSION) == 2,
                          "double-clicking opens the catalog's v002, not the stray v003",
                          lambda: "%s; status %r; row %d take %r v%r; selected %r" % (
                              title(), panel.property("natronPhotoLibraryMessage"), take_row,
                              value(take_row, TAKE_ID), value(take_row, TAKE_VERSION),
                              [i.row() for i in view.selectionModel().selectedIndexes()]), 30.0)
        discard_timer.stop()

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
