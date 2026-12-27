"""Checks the Library's Copy Develop, Paste Develop and Undo Paste Develop.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_paste_develop.py

Asserts, on a catalog of 4 imported images where img_000 has a main take whose graph reads
img_000 and an unrelated overlay.jpg:
  - Copy Develop from img_000's context menu copies that take;
  - Ctrl+Shift+V with img_001 and img_002 selected writes img_001.jpg.v001.ntpz and
    img_002.jpg.v001.ntpz, each reading its own image and still the overlay, and both tiles show a
    take;
  - Undo Paste Develop deletes both files and both tiles lose their take, img_000's take untouched;
  - a develop with no Read of its own image (img_003's take reading img_000) is refused on the
    status line and writes nothing;
  - after a paste, opening another catalog turns Undo Paste Develop off and leaves the pasted file.

Shot: photo-library-paste-develop.png (img_001 and img_002 with their pasted takes).
"""
import os
import shutil
import sys
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
WATCHDOG_S = 240
IMAGE_COUNT = 4

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT, TAKE_NAME = range(ROLE_BASE, ROLE_BASE + 12)

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QImage, QKeyEvent
    from PySide6.QtWidgets import QApplication, QGraphicsView, QListView, QListWidget, QWidget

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

    def write_image(name, hue):
        image = QImage(96, 64, QImage.Format_RGB32)
        image.fill(QColor.fromHsv(hue % 360, 160, 220))
        require(image.save(name, "JPEG"), "write " + name)

    def settled(cond):
        def safe():
            try:
                return bool(cond())
            except Exception:
                return False
        return safe

    def project_text(path):
        """The project.yaml text of a take file."""
        with zipfile.ZipFile(path) as bundle:
            member = [n for n in bundle.namelist() if n.endswith("project.yaml")]
            require(len(member) == 1, "%s has one project.yaml (%r)" % (path, bundle.namelist()))
            return bundle.read(member[0]).decode("utf-8", "replace")

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_paste_develop")
        photos = os.path.join(root, "photos")
        os.makedirs(photos, exist_ok=True)
        for name in sorted(os.listdir(photos)):
            os.remove(os.path.join(photos, name))
        for i in range(IMAGE_COUNT):
            write_image(os.path.join(photos, "img_%03d.jpg" % i), i * 53)
        overlay = os.path.join(root, "overlay.jpg")
        write_image(overlay, 300)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)
        other_catalog_path = os.path.join(root, "other.ntcat")
        if os.path.exists(other_catalog_path):
            os.remove(other_catalog_path)

        def image(i):
            return os.path.join(photos, "img_%03d.jpg" % i)

        def take_file(i):
            return image(i) + ".v001.ntpz"

        gt.section("the source take")
        read = app.createReader(image(0))
        require(read is not None, "create the take's Read")
        second = app.createReader(overlay)
        require(second is not None, "create the unrelated Read")
        output = app.createNode("RenderOutput")
        require(output is not None, "create a RenderOutput", gt.plugin_problem("RenderOutput"))
        require(output.connectInput(0, read), "wire the Read into the RenderOutput")
        require(app.saveProjectAs(take_file(0)), "save the project as img_000's main take")
        yield ("sleep", SETTLE_MS)

        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        rescan = action_named(gui, "Rescan")
        undo = hold(gui.findChild(QAction, "photoLibraryUndoPasteDevelopAction"))
        require(None not in (new_catalog, import_photos, rescan, undo), "the Library menu has the catalog and develop actions")
        hold(rescan)

        def prop(name):
            return panel.property(name)

        def idle():
            return not prop("natronPhotoLibraryBusy") and not prop("natronPhotoLibraryLoading")

        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(prop("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos))
        ok = yield ("until", lambda: prop("natronPhotoLibraryRows") == IMAGE_COUNT and idle(), 60.0)
        require(ok, "the grid reaches %d rows" % IMAGE_COUNT)

        view = hold(panel.findChild(QListView, "photoLibraryView"))
        require(view is not None, "the grid exists")
        model = hold(view.model())
        view.window().activateWindow()

        def row_of(name):
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == name and model.data(i, TAKE_ID) == -1:
                    return r
            return -1

        def takes_of(name):
            r = row_of(name)
            return model.data(model.index(r, 0), TAKE_COUNT) if r >= 0 else None

        def select(file_names):
            sel = view.selectionModel()
            sel.clearSelection()
            found = [row_of(n) for n in file_names]
            for r in found:
                sel.select(model.index(r, 0), QItemSelectionModel.Select)
            sel.setCurrentIndex(model.index(found[0], 0), QItemSelectionModel.NoUpdate)
            return found

        gt.section("rescan finds the source take")
        rescan.trigger()
        ok = yield ("until", settled(lambda: takes_of("img_000.jpg") == 1 and idle()), 60.0)
        require(ok, "img_000 has one take (%r)" % takes_of("img_000.jpg"))

        gt.section("copy develop")
        select(["img_000.jpg"])
        yield ("sleep", SETTLE_MS)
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
            paste_shown = False
            for a in popup.actions():
                text = a.text().replace("&", "")
                if text.split("\t")[0] == "Copy Develop":
                    copy = hold(a)
                    check(text.endswith("Ctrl+Shift+C"), "Copy Develop shows its shortcut (%r)" % text)
                if text.split("\t")[0] == "Paste Develop":
                    paste_shown = True
                    check(not a.isEnabled(), "Paste Develop is disabled before a copy")
            check(paste_shown, "the tile context menu offers Paste Develop")
            if check(copy is not None and copy.isEnabled(), "the tile context menu offers Copy Develop"):
                copy.trigger()
            popup.close()
        ok = yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        check(ok and "error" not in state, "the tile context menu closes (%s)" % state.get("error", ""))
        ok = yield ("until", lambda: prop("natronPhotoLibraryCopiedDevelop") == take_file(0), POLL_TIMEOUT_S)
        require(ok, "img_000's take is copied (%r)" % prop("natronPhotoLibraryCopiedDevelop"))

        gt.section("paste develop")
        targets = ["img_001.jpg", "img_002.jpg"]
        select(targets)
        view.setFocus()
        yield ("sleep", SETTLE_MS)
        modifiers = Qt.ControlModifier | Qt.ShiftModifier
        override = QKeyEvent(QEvent.ShortcutOverride, Qt.Key_V, modifiers)
        QApplication.sendEvent(view, override)
        check(override.isAccepted(), "the grid takes Ctrl+Shift+V before any shortcut")
        QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, Qt.Key_V, modifiers))
        QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, Qt.Key_V, modifiers))
        ok = yield ("until", settled(lambda: all(os.path.exists(take_file(i)) for i in (1, 2))
                                     and all(takes_of(n) == 1 for n in targets) and idle()
                                     and prop("natronPhotoLibraryCanUndoPaste")), 60.0)
        check(ok, "both tiles show a pasted take (files %r, takes %r, report %r)"
              % ([os.path.exists(take_file(i)) for i in (1, 2)], [takes_of(n) for n in targets],
                 prop("natronPhotoLibraryPasteReport")))
        check(not os.path.exists(take_file(3)), "img_003 gets no take")
        check(not os.path.exists(image(0) + ".v002.ntpz"), "img_000's take gets no new version")
        for i in (1, 2):
            if os.path.exists(take_file(i)):
                text = project_text(take_file(i))
                check(os.path.basename(image(i)) in text, "img_%03d's take reads its own image" % i)
                check("img_000.jpg" not in text, "img_%03d's take no longer reads img_000" % i)
                check("overlay.jpg" in text, "img_%03d's take still reads the overlay" % i)
        check(not prop("natronPhotoLibraryPasteReport"), "nothing was skipped (%r)" % prop("natronPhotoLibraryPasteReport"))
        yield ("sleep", 1000)
        gt.shot("photo-library-paste-develop.png")

        gt.section("undo paste develop")
        check(undo.isEnabled(), "Undo Paste Develop is enabled after the paste")
        undo.trigger()
        ok = yield ("until", settled(lambda: not any(os.path.exists(take_file(i)) for i in (1, 2))
                                     and all(takes_of(n) == 0 for n in targets) and idle()), 60.0)
        check(ok, "the pasted takes are gone (files %r, takes %r)"
              % ([os.path.exists(take_file(i)) for i in (1, 2)], [takes_of(n) for n in targets]))
        check(os.path.exists(take_file(0)) and takes_of("img_000.jpg") == 1, "img_000's take is untouched")
        check(not prop("natronPhotoLibraryCanUndoPaste") and not undo.isEnabled(), "there is nothing left to undo")

        def develop_keys(key):
            view.setFocus()
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, key, modifiers))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, key, modifiers))

        gt.section("a develop with no Read of its image is refused")
        shutil.copy(take_file(0), take_file(3))
        rescan.trigger()
        ok = yield ("until", settled(lambda: takes_of("img_003.jpg") == 1 and idle()), 60.0)
        require(ok, "img_003 has the copied take (%r)" % takes_of("img_003.jpg"))
        select(["img_003.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_C)
        ok = yield ("until", lambda: prop("natronPhotoLibraryCopiedDevelop") == take_file(3), POLL_TIMEOUT_S)
        require(ok, "img_003's take is copied (%r)" % prop("natronPhotoLibraryCopiedDevelop"))
        select(["img_001.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_V)
        ok = yield ("until", settled(lambda: "no Read of img_003.jpg" in (prop("natronPhotoLibraryMessage") or "") and idle()), 60.0)
        check(ok, "the status line says the develop has no Read of img_003 (%r)" % prop("natronPhotoLibraryMessage"))
        check(QApplication.activeModalWidget() is None, "no dialog opens for the refusal")
        check(not os.path.exists(take_file(1)), "nothing is written for img_001")
        check(not prop("natronPhotoLibraryCanUndoPaste"), "there is nothing to undo after the refusal")

        gt.section("undo does not follow into another catalog")
        select(["img_000.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_C)
        ok = yield ("until", lambda: prop("natronPhotoLibraryCopiedDevelop") == take_file(0), POLL_TIMEOUT_S)
        require(ok, "img_000's take is copied again (%r)" % prop("natronPhotoLibraryCopiedDevelop"))
        select(["img_001.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_V)
        ok = yield ("until", settled(lambda: os.path.exists(take_file(1)) and idle()
                                     and prop("natronPhotoLibraryCanUndoPaste")), 60.0)
        require(ok, "img_001 gets the pasted take (report %r)" % prop("natronPhotoLibraryPasteReport"))
        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(other_catalog_path))
        ok = yield ("until", lambda: prop("natronPhotoLibraryCatalog") == other_catalog_path and idle(), POLL_TIMEOUT_S)
        require(ok, "the other catalog is open (%r)" % prop("natronPhotoLibraryCatalog"))
        check(not prop("natronPhotoLibraryCanUndoPaste") and not undo.isEnabled(),
              "Undo Paste Develop is off in the other catalog")
        check(os.path.exists(take_file(1)), "the pasted take stays on disk")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
