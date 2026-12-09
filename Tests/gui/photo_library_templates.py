"""Checks photo starter templates in the Library.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_templates.py

Saves two templates into ~/.Natron/PhotoTemplates (the harness HOME): one with a Dot named
photoTemplateMarker, one plain. On a catalog of 4 imported images, none with a take, asserts:
  - New Take's Start From lists "Built-in Take" first and both templates, preselected to the
    Photo Default Template preference;
  - a take started from the marker template holds the marker node and a Read of its own photo;
  - with the preference on the marker template, double-clicking a photo with no take creates a
    take with the marker, and New Take preselects the marker template;
  - Copy Develop on a photo with no take copies the default develop, and Paste Develop onto another
    photo gives it a take with the marker reading that photo, writing nothing beside the source;
  - a template added while Natron runs is listed by Preferences once it opens.

The templates are removed and the preference set back to the built-in take at the end.

Shot: photo-library-templates.png (the New Take dialog with the marker template preselected).
"""
import os
import sys
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
WATCHDOG_S = 300
IMAGE_COUNT = 4

MARKER = "photoTemplateMarker"
MARKER_TEMPLATE = "photo_templates_marker"
PLAIN_TEMPLATE = "photo_templates_plain"
LATE_TEMPLATE = "photo_templates_late"
BUILTIN_LABEL = "Built-in Take"

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT, TAKE_NAME = range(ROLE_BASE, ROLE_BASE + 12)

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QImage, QKeyEvent
    from PySide6.QtWidgets import (QApplication, QComboBox, QGraphicsView, QLineEdit, QListView, QListWidget,
                                   QMessageBox, QWidget)

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def preseed_no_update_check():
        param = NatronEngine.natron.getSettings().getParam("checkForUpdates")
        if param is None:
            report("NOTE Preferences have no checkForUpdates")
            return
        param.setValue(False)

    preseed_no_update_check()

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

    def open_prefs():
        for w in gt.widgets_of("PreferencesPanel"):
            if w.isVisible():
                return w
        return None

    def action_named(gui, text):
        # Library actions live in the Library panel's menu; the rest are in the main window's menus.
        library = gui.findChild(QWidget, "photoLibraryMenu")
        candidates = (list(library.actions()) if library is not None else []) + list(gui.findChildren(QAction))
        for a in candidates:
            if a.text().replace("&", "").split("\t")[0] == text:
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
        """The project.yaml text of a take or template file."""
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

        templates = os.path.join(os.path.expanduser("~"), ".Natron", "PhotoTemplates")
        os.makedirs(templates, exist_ok=True)

        def template_file(name):
            return os.path.join(templates, name + ".ntpz")

        def remove_templates():
            for name in (MARKER_TEMPLATE, PLAIN_TEMPLATE, LATE_TEMPLATE):
                if os.path.exists(template_file(name)):
                    os.remove(template_file(name))

        remove_templates()

        root = os.path.join(gt.OUT, "photo_library_templates")
        photos = os.path.join(root, "photos")
        os.makedirs(photos, exist_ok=True)
        for name in sorted(os.listdir(photos)):
            os.remove(os.path.join(photos, name))
        for i in range(IMAGE_COUNT):
            write_image(os.path.join(photos, "img_%03d.jpg" % i), i * 53)
        template_source = os.path.join(root, "template_source.jpg")
        write_image(template_source, 300)
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        def image(i):
            return os.path.join(photos, "img_%03d.jpg" % i)

        def take_file(i, take=""):
            return image(i) + "." + (take + "." if take else "") + "v001.ntpz"

        settings = NatronEngine.natron.getSettings()
        preference = settings.getParam("photoDefaultTemplate")
        require(preference is not None, "Preferences have photoDefaultTemplate")

        def option_ids():
            return [preference.getOption(i) for i in range(preference.getNumOptions())]

        def refresh_preferences():
            """Opens and closes Preferences, which re-reads the templates folder."""
            QMetaObject.invokeMethod(gui, "showSettings")
            opened = yield ("until", lambda: open_prefs() is not None, POLL_TIMEOUT_S)
            check(opened, "the Preferences window opens")
            yield ("sleep", SETTLE_MS)
            prefs = open_prefs()
            if prefs is not None:
                prefs.close()
            yield ("until", lambda: open_prefs() is None, POLL_TIMEOUT_S)

        gt.section("templates")
        read = app.createReader(template_source)
        require(read is not None, "create the template's Read")
        output = app.createNode("RenderOutput")
        require(output is not None, "create a RenderOutput", gt.plugin_problem("RenderOutput"))
        require(output.connectInput(0, read), "wire the Read into the RenderOutput")
        require(app.saveProjectAs(template_file(PLAIN_TEMPLATE)), "save the plain template")
        marker = app.createNode("Dot")
        require(marker is not None, "create the marker node")
        require(marker.setScriptName(MARKER), "name the marker node")
        require(app.saveProjectAs(template_file(MARKER_TEMPLATE)), "save the marker template")
        require(MARKER in project_text(template_file(MARKER_TEMPLATE)), "the marker template holds the marker")
        require(MARKER not in project_text(template_file(PLAIN_TEMPLATE)), "the plain template has no marker")
        require(app.resetProject(), "reset the project so no template stays open")
        yield ("sleep", SETTLE_MS)

        yield from refresh_preferences()
        ids = option_ids()
        check(bool(ids) and ids[0] == "builtin", "the preference lists the built-in take first (%r)" % ids)
        preference.setValue(0)

        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
        require(panel is not None, "the Library panel exists")
        new_catalog = action_named(gui, "New Catalog...")
        import_photos = action_named(gui, "Import Photos...")
        new_take = action_named(gui, "New Take...")
        require(None not in (new_catalog, import_photos, new_take), "the Library menu has the catalog and take actions")
        hold(new_take)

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

        def discard_save_prompt():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and "Save changes" in box.text():
                discard = box.button(QMessageBox.StandardButton.Discard)
                if discard is not None:
                    discard.click()

        discard_timer = QTimer()
        discard_timer.timeout.connect(discard_save_prompt)
        discard_timer.start(200)

        def start_from_items(dialog):
            combo = dialog.findChild(QComboBox, "PhotoNewTakeTemplate")
            if combo is None:
                return None, []
            return combo, [combo.itemText(i) for i in range(combo.count())]

        gt.section("new take from a template")
        select(["img_000.jpg"])
        yield ("sleep", SETTLE_MS)
        seen = {}

        def pick_marker(dialog):
            combo, items = start_from_items(dialog)
            seen["items"] = items
            seen["current"] = combo.currentText() if combo is not None else None
            name = dialog.findChild(QLineEdit, "PhotoNewTakeName")
            seen["name"] = name is not None
            if name is not None:
                name.setText("look")
            if combo is not None and MARKER_TEMPLATE in items:
                combo.setCurrentIndex(items.index(MARKER_TEMPLATE))

        yield from gt.run_modal(new_take, "PhotoNewTakeDialog", pick_marker)
        items = seen.get("items", [])
        check(seen.get("name", False), "New Take has the take name field")
        check(bool(items) and items[0] == BUILTIN_LABEL, "Start From lists the built-in take first (%r)" % items)
        check(MARKER_TEMPLATE in items and PLAIN_TEMPLATE in items, "Start From lists both templates (%r)" % items)
        check(seen.get("current") == BUILTIN_LABEL, "Start From preselects the built-in preference (%r)" % seen.get("current"))
        ok = yield ("until", lambda: os.path.exists(take_file(0, "look")), 30.0)
        check(ok, "the look take of img_000 is written (status %r)" % prop("natronPhotoLibraryMessage"))
        if ok:
            text = project_text(take_file(0, "look"))
            check(MARKER in text, "the take holds the template's marker node")
            check("img_000.jpg" in text, "the take reads img_000")
            check("template_source.jpg" not in text, "the take no longer reads the template's image")
        ok = yield ("until", lambda: "look" in gui.windowTitle(), 30.0)
        check(ok, "the new take opens (title %r)" % gui.windowTitle())

        gt.section("double-click uses the default template")
        ids = option_ids()
        require(MARKER_TEMPLATE + ".ntpz" in ids, "the preference lists the marker template (%r)" % ids)
        preference.setValue(ids.index(MARKER_TEMPLATE + ".ntpz"))
        yield ("sleep", SETTLE_MS)
        view.doubleClicked.emit(model.index(row_of("img_001.jpg"), 0))
        ok = yield ("until", lambda: "img_001.jpg - main - v001" in gui.windowTitle(), 30.0)
        check(ok, "the double-click opens img_001's new main take (title %r; status %r)"
              % (gui.windowTitle(), prop("natronPhotoLibraryMessage")))
        if os.path.exists(take_file(1)):
            text = project_text(take_file(1))
            check(MARKER in text, "img_001's take holds the marker node")
            check("img_001.jpg" in text, "img_001's take reads img_001")
        else:
            check(False, "img_001's main take is on disk")

        seen = {}

        def look_at_preselection(dialog):
            combo, items = start_from_items(dialog)
            seen["current"] = combo.currentText() if combo is not None else None
            QApplication.processEvents()
            gt.shot("photo-library-templates.png")

        select(["img_003.jpg"])
        yield ("sleep", SETTLE_MS)
        yield from gt.run_modal(new_take, "PhotoNewTakeDialog", look_at_preselection, accept=False)
        check(seen.get("current") == MARKER_TEMPLATE, "New Take preselects the default template (%r)" % seen.get("current"))
        check(not os.path.exists(take_file(3)), "a cancelled New Take writes nothing")

        gt.section("copy develop from a photo with no take")
        modifiers = Qt.ControlModifier | Qt.ShiftModifier

        def develop_keys(key):
            view.setFocus()
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, key, modifiers))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, key, modifiers))

        require(takes_of("img_002.jpg") == 0, "img_002 has no take (%r)" % takes_of("img_002.jpg"))
        select(["img_002.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_C)
        expected = "Copied the default develop (%s)" % MARKER_TEMPLATE
        ok = yield ("until", lambda: expected in (prop("natronPhotoLibraryMessage") or ""), POLL_TIMEOUT_S)
        check(ok, "the status line says the default develop was copied (%r)" % prop("natronPhotoLibraryMessage"))
        copied = prop("natronPhotoLibraryCopiedDevelop") or ""
        check(bool(copied) and os.path.exists(copied), "a develop file is copied (%r)" % copied)
        check(not os.path.exists(take_file(2)), "nothing is written beside img_002")

        select(["img_003.jpg"])
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_V)
        ok = yield ("until", settled(lambda: os.path.exists(take_file(3)) and takes_of("img_003.jpg") == 1 and idle()), 60.0)
        check(ok, "img_003 gets a pasted take (report %r, status %r)"
              % (prop("natronPhotoLibraryPasteReport"), prop("natronPhotoLibraryMessage")))
        if os.path.exists(take_file(3)):
            text = project_text(take_file(3))
            check(MARKER in text, "img_003's pasted take holds the marker node")
            check("img_003.jpg" in text, "img_003's pasted take reads img_003")
            check("img_002.jpg" not in text, "img_003's pasted take does not read img_002")
        check(not os.path.exists(take_file(2)), "img_002 still has no take file")

        gt.section("preferences list a template added while running")
        with open(template_file(PLAIN_TEMPLATE), "rb") as src, open(template_file(LATE_TEMPLATE), "wb") as dst:
            dst.write(src.read())
        check(LATE_TEMPLATE + ".ntpz" not in option_ids(), "the late template is not listed before Preferences opens")
        QMetaObject.invokeMethod(gui, "showSettings")
        ok = yield ("until", lambda: open_prefs() is not None, POLL_TIMEOUT_S)
        check(ok, "the Preferences window opens")
        yield ("sleep", SETTLE_MS)
        ids = option_ids()
        check(bool(ids) and ids[0] == "builtin", "Preferences list the built-in take first (%r)" % ids)
        for name in (LATE_TEMPLATE, MARKER_TEMPLATE, PLAIN_TEMPLATE):
            check(name + ".ntpz" in ids, "Preferences list %s (%r)" % (name, ids))
        check(preference.getOption(preference.getValue()) == MARKER_TEMPLATE + ".ntpz",
              "the default template stays chosen (%r)" % preference.getOption(preference.getValue()))
        prefs = open_prefs()
        if prefs is not None:
            prefs.close()
        yield ("until", lambda: open_prefs() is None, POLL_TIMEOUT_S)

        discard_timer.stop()
        preference.setValue(0)
        remove_templates()

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
