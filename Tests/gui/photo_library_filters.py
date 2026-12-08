"""Checks the Library's filter bar and collection sidebar.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_filters.py

Asserts, on a catalog of 6 imported images rated 4, 4, 5 and the rest unrated:
  - the filter bar opens, and a rating of at least 4 leaves exactly the three tiles rated 4 or 5;
    Clear brings all six back;
  - Save as Smart Collection stores the filter as a smart collection; rating a fourth image 5
    afterwards puts it in that collection when the collection is shown;
  - a manual collection made with the Collections New button gets two tiles through the tile
    context menu's Add to Collection, loses one through Remove from <name>, and gains one by a
    drop of tiles on it in the sidebar.

Shots: photo-library-filters.png (rating filter applied, bar open) and
photo-library-collections.png (the manual collection shown).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 10.0
SETTLE_MS = 500
WATCHDOG_S = 180
IMAGE_COUNT = 6
SMART_NAME = "Four Plus"
MANUAL_NAME = "Keepers"

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING = range(ROLE_BASE, ROLE_BASE + 6)
COLLECTION_ID_ROLE = 0x0100 + 2

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QDragEnterEvent, QDragMoveEvent, QDropEvent, QImage, QKeyEvent
    from PySide6.QtWidgets import (QApplication, QComboBox, QGraphicsView, QListView, QListWidget,
                                   QPushButton, QSpinBox, QToolButton, QTreeView, QWidget)

    import guitest as gt
    from guitest import check, report, require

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
            image = QImage(96, 64, QImage.Format_RGB32)
            image.fill(QColor.fromHsv((i * 41) % 360, 160, 220))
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

        root = os.path.join(gt.OUT, "photo_library_filters")
        photos = os.path.join(root, "photos")
        write_images(photos, IMAGE_COUNT)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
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

        view = hold(panel.findChild(QListView, "photoLibraryView"))
        folders = hold(panel.findChild(QTreeView, "photoLibraryFolders"))
        manual_tree = hold(panel.findChild(QTreeView, "photoLibraryCollections"))
        smart_tree = hold(panel.findChild(QTreeView, "photoLibrarySmartCollections"))
        toggle = hold(panel.findChild(QToolButton, "photoFilterToggle"))
        rating_op = hold(panel.findChild(QComboBox, "photoFilterRatingOp"))
        rating = hold(panel.findChild(QSpinBox, "photoFilterRating"))
        clear = hold(panel.findChild(QPushButton, "photoFilterClear"))
        save_smart = hold(panel.findChild(QPushButton, "photoFilterSaveSmart"))
        new_collection = hold(panel.findChild(QToolButton, "photoLibraryNewCollection"))
        require(None not in (view, folders, manual_tree, smart_tree, toggle, rating_op, rating, clear,
                             save_smart, new_collection), "the filter bar and sidebar controls exist")
        model = hold(view.model())
        view.window().activateWindow()

        def rows():
            return model.rowCount()

        def names():
            return sorted(model.data(model.index(r, 0), FILE_NAME) for r in range(model.rowCount()))

        def row_of(name):
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == name and model.data(i, TAKE_ID) == -1:
                    return r
            return -1

        def select(file_names):
            sel = view.selectionModel()
            sel.clearSelection()
            found = [row_of(n) for n in file_names]
            for r in found:
                sel.select(model.index(r, 0), QItemSelectionModel.Select)
            sel.setCurrentIndex(model.index(found[0], 0), QItemSelectionModel.NoUpdate)
            return found

        def press(key):
            view.setFocus()
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, key, Qt.NoModifier))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, key, Qt.NoModifier))

        def rating_of(name):
            r = row_of(name)
            return model.data(model.index(r, 0), RATING) if r >= 0 else None

        def expect(cond, label, observed, timeout=POLL_TIMEOUT_S):
            # The grid loads off the GUI thread: a row count is only final once no load runs.
            ok = yield ("until", settled(lambda: not panel.property("natronPhotoLibraryLoading") and cond()), timeout)
            check(ok, "%s (observed %s)" % (label, observed()))
            return ok

        def collections_of(kind):
            out = {}
            for entry in panel.property("natronPhotoLibraryCollections") or []:
                parts = entry.split(" ", 3)
                if len(parts) == 4 and parts[0] == kind:
                    out[parts[3]] = int(parts[1])
            return out

        def item_of(tree, collection_id):
            m = tree.model()

            def walk(parent):
                for r in range(m.rowCount(parent)):
                    i = m.index(r, 0, parent)
                    if m.data(i, COLLECTION_ID_ROLE) == collection_id:
                        return i
                    found = walk(i)
                    if found is not None:
                        return found
                return None
            from PySide6.QtCore import QModelIndex
            return walk(QModelIndex())

        def show_all():
            folders.setCurrentIndex(folders.model().index(0, 0))
            yield from expect(lambda: panel.property("natronPhotoLibraryScope") == "catalog" and rows() == IMAGE_COUNT,
                              "All Photos shows every image",
                              lambda: "%s, %d rows" % (panel.property("natronPhotoLibraryScope"), rows()))

        def show_collection(tree, collection_id, count, label):
            index = item_of(tree, collection_id)
            if not check(index is not None, "%s is in the sidebar" % label):
                return False
            tree.setCurrentIndex(index)
            return (yield from expect(lambda: panel.property("natronPhotoLibraryScope") == "collection:%d" % collection_id
                                      and rows() == count, "%s shows %d images" % (label, count),
                                      lambda: "%s, %s" % (panel.property("natronPhotoLibraryScope"), names())))

        def tile_menu(file_name, pick, what):
            """Opens the grid's context menu over file_name (modal, so posted), triggers pick(popup)."""
            state = {}
            r = row_of(file_name)
            point = view.visualRect(model.index(r, 0)).center()

            def opener():
                try:
                    view.customContextMenuRequested.emit(point)
                except Exception:
                    state["error"] = traceback.format_exc()
                finally:
                    state["closed"] = True

            QTimer.singleShot(0, opener)
            ok = yield ("until", lambda: QApplication.activePopupWidget() is not None or state.get("closed", False),
                        POLL_TIMEOUT_S)
            popup = hold(QApplication.activePopupWidget())
            if not check(ok and popup is not None, "the tile context menu opens for " + what):
                yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
                return False
            done = False
            try:
                action = pick(popup)
                if check(action is not None and action.isEnabled(), "the tile context menu offers " + what):
                    action.trigger()
                    done = True
            finally:
                popup.close()
            ok = yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
            check(ok and "error" not in state, "the tile context menu closes (%s)" % state.get("error", ""))
            return done

        def action_text(actions, text):
            for a in actions:
                if a.text().replace("&", "") == text:
                    return hold(a)
            return None

        gt.section("rating")
        for files, key in ((["img_000.jpg", "img_001.jpg"], Qt.Key_4), (["img_002.jpg"], Qt.Key_5)):
            select(files)
            press(key)
        yield from expect(lambda: [rating_of("img_00%d.jpg" % i) for i in range(4)] == [4, 4, 5, 0],
                          "three tiles are rated 4, 4 and 5",
                          lambda: [rating_of("img_00%d.jpg" % i) for i in range(IMAGE_COUNT)])

        gt.section("filter bar")
        toggle.setChecked(True)
        yield from expect(lambda: panel.property("natronPhotoLibraryFilterBarOpen") is True and rating_op.isVisible(),
                          "the filter bar opens", lambda: panel.property("natronPhotoLibraryFilterBarOpen"))
        rating_op.setCurrentIndex(rating_op.findText("≥"))
        rating.setValue(4)
        yield from expect(lambda: names() == ["img_000.jpg", "img_001.jpg", "img_002.jpg"],
                          "a rating of at least 4 leaves the three rated tiles", names)
        check(all(model.data(model.index(r, 0), RATING) >= 4 for r in range(rows())), "every tile shown is rated 4 or more")
        check('"rating"' in (panel.property("natronPhotoLibraryFilter") or ""),
              "the filter property holds the rating (%r)" % panel.property("natronPhotoLibraryFilter"))
        yield ("sleep", 1500)
        gt.shot("photo-library-filters.png")

        gt.section("smart collection")
        yield from gt.run_modal(save_smart.click, "PhotoCollectionNameDialog", lambda d: d.setTextValue(SMART_NAME))
        yield from expect(lambda: SMART_NAME in collections_of("smart"), "the smart collection is saved",
                          lambda: panel.property("natronPhotoLibraryCollections"))
        smart_id = collections_of("smart").get(SMART_NAME, -1)
        clear.click()
        yield from expect(lambda: rows() == IMAGE_COUNT and panel.property("natronPhotoLibraryFilter") in ("", "{}"),
                          "Clear shows every image again",
                          lambda: "%d rows, %r" % (rows(), panel.property("natronPhotoLibraryFilter")))
        select(["img_003.jpg"])
        press(Qt.Key_5)
        yield from expect(lambda: rating_of("img_003.jpg") == 5, "img_003 is rated 5", lambda: rating_of("img_003.jpg"))
        yield from show_collection(smart_tree, smart_id, 4, "the smart collection")
        check("img_003.jpg" in names(), "the newly rated image is in the smart collection (%s)" % names())

        gt.section("manual collection")
        yield from gt.run_modal(new_collection.click, "PhotoCollectionNameDialog", lambda d: d.setTextValue(MANUAL_NAME))
        yield from expect(lambda: MANUAL_NAME in collections_of("manual"), "the manual collection is created",
                          lambda: panel.property("natronPhotoLibraryCollections"))
        manual_id = collections_of("manual").get(MANUAL_NAME, -1)
        yield from show_all()

        select(["img_000.jpg", "img_001.jpg"])

        def add_to_manual(popup):
            entry = action_text(popup.actions(), "Add to Collection")
            submenu = gt.menu_of(entry) if entry is not None else None
            return action_text(submenu.actions(), MANUAL_NAME) if submenu is not None else None

        yield from tile_menu("img_000.jpg", add_to_manual, "Add to Collection > " + MANUAL_NAME)
        yield from show_collection(manual_tree, manual_id, 2, "the manual collection after Add to Collection")
        check(names() == ["img_000.jpg", "img_001.jpg"], "it holds the two selected images (%s)" % names())

        select(["img_000.jpg"])
        yield from tile_menu("img_000.jpg", lambda p: action_text(p.actions(), "Remove from " + MANUAL_NAME),
                             "Remove from " + MANUAL_NAME)
        yield from expect(lambda: names() == ["img_001.jpg"], "Remove from %s takes the tile out" % MANUAL_NAME, names)

        gt.section("drop on a collection")
        yield from show_all()
        r = row_of("img_004.jpg")
        mime = hold(model.mimeData([model.index(r, 0)]))
        target = item_of(manual_tree, manual_id)
        if check(mime is not None and target is not None, "the tile drags and the collection is a drop target"):
            point = QPointF(manual_tree.visualRect(target).center())
            # QApplication routes a Drop only to the widget that accepted the preceding DragEnter, so a
            # bare Drop never reaches the sidebar.
            viewport = manual_tree.viewport()
            QApplication.sendEvent(viewport, QDragEnterEvent(point.toPoint(), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
            QApplication.sendEvent(viewport, QDragMoveEvent(point.toPoint(), Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
            QApplication.sendEvent(viewport, QDropEvent(point, Qt.CopyAction, mime, Qt.LeftButton, Qt.NoModifier))
            yield ("sleep", SETTLE_MS)
            yield from show_collection(manual_tree, manual_id, 2, "the manual collection after the drop")
            check(names() == ["img_001.jpg", "img_004.jpg"], "the dropped image joined it (%s)" % names())
        yield ("sleep", 1500)
        gt.shot("photo-library-collections.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
