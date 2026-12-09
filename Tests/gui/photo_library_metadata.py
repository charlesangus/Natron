"""Checks the Library's metadata pane, keyword tree and Copy / Paste Metadata.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_metadata.py

Asserts, on a catalog of 6 imported images, img_003 to img_005 rated 1, 2 and 3:
  - with img_000 and img_001 selected, typing Places|Paris in the keyword entry gives both of them
    the keyword, and the keyword tree shows Paris under an expanded Places, ticked;
  - with both still selected, a caption typed in the pane reaches both images;
  - Copy Metadata on img_000, then Paste Metadata with only Keywords ticked onto img_003 to img_005,
    gives the three of them Places|Paris and leaves their ratings at 1, 2 and 3.

Shots: photo-library-keywords.png (Places > Paris ticked for the two images) and
photo-library-metadata.png (the pane after the shared caption).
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
KEYWORD = "Places|Paris"
CAPTION = "Morning light over the river"

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING = range(ROLE_BASE, ROLE_BASE + 6)
KEYWORD_PATH_ROLE = 0x0100 + 1

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, QModelIndex, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QImage, QKeyEvent
    from PySide6.QtWidgets import (QApplication, QCheckBox, QGraphicsView, QLineEdit, QListView, QListWidget,
                                   QPlainTextEdit, QTreeView, QWidget)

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
            image.fill(QColor.fromHsv((i * 53) % 360, 160, 220))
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

        root = os.path.join(gt.OUT, "photo_library_metadata")
        photos = os.path.join(root, "photos")
        write_images(photos, IMAGE_COUNT)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        paste_metadata = action_named(gui, "Paste Metadata...")
        require(None not in (new_catalog, import_photos, paste_metadata), "the Library menu has the catalog and metadata actions")
        hold(paste_metadata)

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
        pane = hold(panel.findChild(QWidget, "photoMetadataPane"))
        tree = hold(panel.findChild(QTreeView, "photoKeywordTree"))
        entry = hold(panel.findChild(QLineEdit, "photoKeywordEntry"))
        caption = hold(panel.findChild(QPlainTextEdit, "photoMetadataCaption"))
        require(None not in (view, pane, tree, entry, caption), "the metadata pane and its controls exist")
        require(pane.isVisible() and tree.isVisible(), "the metadata pane is shown beside the grid")
        model = hold(view.model())
        view.window().activateWindow()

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

        def pane_idle():
            # Loading stays set while an edit is queued or being written, not only while reading.
            return not pane.property("natronPhotoMetadataLoading")

        def pane_ready(count):
            return lambda: pane.property("natronPhotoMetadataItems") == count and pane_idle()

        def show(file_names):
            select(file_names)
            ok = yield ("until", settled(pane_ready(len(file_names))), POLL_TIMEOUT_S)
            check(ok, "the pane shows %s (items %r, loading %r)" % (", ".join(file_names), pane.property("natronPhotoMetadataItems"),
                                                                    pane.property("natronPhotoMetadataLoading")))
            return ok

        def tree_state(path):
            for line in pane.property("natronPhotoKeywordTree") or []:
                parts = line.split(" ", 2)
                if len(parts) == 3 and parts[2] == path:
                    return parts[0]
            return None

        def tree_index(path):
            m = tree.model()

            def walk(parent):
                for r in range(m.rowCount(parent)):
                    i = m.index(r, 0, parent)
                    if m.data(i, KEYWORD_PATH_ROLE) == path:
                        return i
                    found = walk(i)
                    if found is not None:
                        return found
                return None
            return walk(QModelIndex())

        def holds_keyword(names, path):
            for name in names:
                yield from show([name])
                ok = yield ("until", settled(lambda: tree_state(path) == "checked"), POLL_TIMEOUT_S)
                check(ok, "%s holds %s (tree: %s)" % (name, path, pane.property("natronPhotoKeywordTree")))

        gt.section("ratings")
        for name, key in (("img_003.jpg", Qt.Key_1), ("img_004.jpg", Qt.Key_2), ("img_005.jpg", Qt.Key_3)):
            select([name])
            press(key)
        ok = yield ("until", settled(lambda: [rating_of("img_00%d.jpg" % i) for i in (3, 4, 5)] == [1, 2, 3]), POLL_TIMEOUT_S)
        require(ok, "img_003 to img_005 are rated 1, 2 and 3 (%s)" % [rating_of("img_00%d.jpg" % i) for i in range(IMAGE_COUNT)])

        gt.section("keyword entry")
        two = ["img_000.jpg", "img_001.jpg"]
        yield from show(two)
        ok = yield ("until", lambda: entry.isEnabled(), POLL_TIMEOUT_S)
        require(ok, "the keyword entry is enabled for the two images")
        entry.setText(KEYWORD)
        QApplication.sendEvent(entry, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))
        QApplication.sendEvent(entry, QKeyEvent(QEvent.KeyRelease, Qt.Key_Return, Qt.NoModifier))
        ok = yield ("until", settled(lambda: pane_idle() and tree_state(KEYWORD) == "checked" and tree_state("Places") is not None), POLL_TIMEOUT_S)
        check(ok, "the tree shows %s ticked for the two images (%s)" % (KEYWORD, pane.property("natronPhotoKeywordTree")))
        check(entry.text() == "", "the entry clears once the keyword is added (%r)" % entry.text())
        paris = tree_index(KEYWORD)
        places = tree_index("Places")
        if check(paris is not None and places is not None, "the tree has Places and Places > Paris"):
            check(paris.parent() == places, "Paris sits under Places")
            check(tree.isExpanded(places), "Places is expanded to show the ticked Paris")
            ticked = tree.model().data(paris, Qt.CheckStateRole)
            check(ticked == Qt.Checked or ticked == 2, "Paris's check box is ticked (%r)" % ticked)
        yield ("sleep", 1000)
        gt.shot("photo-library-keywords.png")
        yield from holds_keyword(two, KEYWORD)
        yield from show(["img_002.jpg"])
        check(tree_state(KEYWORD) == "unchecked", "img_002 does not hold %s (%s)" % (KEYWORD, tree_state(KEYWORD)))

        gt.section("shared caption")
        yield from show(two)
        check(pane.property("natronPhotoMetadataCaption") == "", "the two images start without a caption (%r)"
              % pane.property("natronPhotoMetadataCaption"))
        caption.setFocus()
        caption.setPlainText(CAPTION)
        ok = yield ("until", settled(lambda: pane_idle() and pane.property("natronPhotoMetadataCaption") == CAPTION), POLL_TIMEOUT_S)
        check(ok, "the caption is saved for the selection (%r)" % pane.property("natronPhotoMetadataCaption"))
        yield ("sleep", 1000)
        gt.shot("photo-library-metadata.png")
        for name in two:
            yield from show([name])
            check(pane.property("natronPhotoMetadataCaption") == CAPTION,
                  "%s has the caption (%r)" % (name, pane.property("natronPhotoMetadataCaption")))

        gt.section("copy and paste")
        yield from show(["img_000.jpg"])
        state = {}
        point = view.visualRect(model.index(row_of("img_000.jpg"), 0)).center()

        def opener():
            try:
                view.customContextMenuRequested.emit(point)
            except Exception:
                state["error"] = traceback.format_exc()
            finally:
                state["closed"] = True

        QTimer.singleShot(0, opener)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None or state.get("closed", False), POLL_TIMEOUT_S)
        popup = hold(QApplication.activePopupWidget())
        if check(ok and popup is not None, "the tile context menu opens"):
            copy = None
            for a in popup.actions():
                if a.text().replace("&", "") == "Copy Metadata":
                    copy = hold(a)
            if check(copy is not None and copy.isEnabled(), "the tile context menu offers Copy Metadata"):
                copy.trigger()
            popup.close()
        ok = yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        check(ok and "error" not in state, "the tile context menu closes (%s)" % state.get("error", ""))
        check(panel.property("natronPhotoLibraryCopiedMetadata") == "img_000.jpg",
              "the metadata of img_000 is copied (%r)" % panel.property("natronPhotoLibraryCopiedMetadata"))

        three = ["img_003.jpg", "img_004.jpg", "img_005.jpg"]
        yield from show(three)

        def keywords_only(dialog):
            for field in ("Rating", "Pick", "Label", "Title", "Caption"):
                box = dialog.findChild(QCheckBox, "photoMetadataSync" + field)
                require(box is not None, "the paste dialog offers " + field)
                box.setChecked(False)
            box = dialog.findChild(QCheckBox, "photoMetadataSyncKeywords")
            require(box is not None, "the paste dialog offers Keywords")
            box.setChecked(True)

        yield from gt.run_modal(paste_metadata, "PhotoMetadataSyncDialog", keywords_only)
        ok = yield ("until", settled(lambda: not panel.property("natronPhotoLibraryBusy") and pane_idle()
                                     and tree_state(KEYWORD) == "checked"), POLL_TIMEOUT_S)
        check(ok, "the three images show %s ticked after the paste (%s)" % (KEYWORD, pane.property("natronPhotoKeywordTree")))
        yield from holds_keyword(three, KEYWORD)
        check([rating_of(n) for n in three] == [1, 2, 3],
              "their ratings are unchanged (%s)" % [rating_of(n) for n in three])
        yield from show(three)
        check(pane.property("natronPhotoMetadataCaption") == "",
              "their captions are unchanged (%r)" % pane.property("natronPhotoMetadataCaption"))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
