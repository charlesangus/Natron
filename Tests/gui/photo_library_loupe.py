"""Checks the Library panel's loupe and compare in the main Viewer.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_library_loupe.py

Asserts, on a catalog of 3 imported images where the first also has the take main:
  - selecting one tile puts a hidden Read of that image on a free Viewer input, made input A, at the
    image's own size, and the project's node list does not change;
  - Right steps to the next image while the loupe is shown;
  - Esc closes the loupe: the Viewer's A input and the project's own input are as they were;
  - selecting the main take shows the take's project (a hidden group fed by its thumbnail RenderOutput);
  - selecting the collapsed row of an image that has a take shows its default take;
  - saving the project while the loupe is open writes no loupe node, no connection to one, and the Viewer's
    A, B, operation, wipe and clip knobs as they were before it opened;
  - opening the compare and closing the loupe add no undo entry;
  - opening and closing the loupe leaves the project saved: no auto-save runs and the window is not
    marked modified (the auto-save delay is set to 1 s so a triggered one would land);
  - selecting two tiles makes them the Viewer's A and B inputs with the wipe on; a third selection
    goes back to one image; Esc then restores the Viewer;
  - on a Viewer with no inputs, whose A and B are both none, closing the loupe leaves A and B none;
  - the take's Read repeats its edge pixels (Black Outside off), yet the loupe draws nothing outside the
    take's format: its hidden group feeds the Output through a Crop, and the view around the picture is not
    the picture's colour;
  - with the camera raw fixtures checked out (Git LFS), an imported CR2 shows developed: the loupe's group
    holds the Develop RAW chain under its Read, then the Crop.

Shots: photo-library-loupe.png (one image), photo-library-compare.png (two images in the wipe).
"""
import os
import shutil
import sys
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
AUTOSAVE_DELAY_S = 1
SETTLE_MS = 500
WATCHDOG_S = 180
IMAGE_COUNT = 3
IMAGE_SIZES = [(96, 64), (160, 120), (200, 100)]
RAW_FIXTURE = "canon-eos-5d-mark-iii.cr2"
DEVELOP_CHAIN = ["RawPrepare", "RawTemperature", "RawHighlights", "RawDemosaic", "RawInputColor", "RawColorCalibration"]

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT, TAKE_NAME = range(ROLE_BASE, ROLE_BASE + 12)
YELLOW = 2

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, QPointF, Qt, QTimer
    from PySide6.QtGui import QAction, QColor, QGuiApplication, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import (QApplication, QDialog, QFileDialog, QGraphicsView, QListView,
                                   QListWidget, QMenu, QWidget)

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
            width, height = IMAGE_SIZES[i]
            image = QImage(width, height, QImage.Format_RGB32)
            image.fill(QColor.fromHsv((i * 17) % 360, 160, 220))
            require(image.save(name, "JPEG"), "write " + name)

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        root = os.path.join(gt.OUT, "photo_library_loupe")
        photos = os.path.join(root, "photos")
        write_images(photos, IMAGE_COUNT)
        for take_file in ("img_000.jpg.v001.ntpz",):
            if os.path.exists(os.path.join(photos, take_file)):
                os.remove(os.path.join(photos, take_file))
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        autosave_delay = NatronEngine.natron.getSettings().getParam("autoSaveDelay")
        require(autosave_delay is not None, "the Preferences have an auto-save delay")
        previous_autosave_delay = autosave_delay.get()
        autosave_delay.set(AUTOSAVE_DELAY_S)

        gt.section("the project and the take file")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "the project has a Viewer")
        read = app.createReader(os.path.join(photos, "img_000.jpg"))
        require(read is not None, "create the take's Read")
        black_outside = read.getParam("blackOutside")
        require(black_outside is not None, "the take's Read has Black Outside")
        black_outside.set(False)
        output = app.createNode("RenderOutput")
        require(output is not None, "create a RenderOutput", gt.plugin_problem("RenderOutput"))
        purpose = output.getParam("purpose")
        require(purpose is not None, "the RenderOutput has a purpose")
        purpose.set("thumbnail")
        require(output.connectInput(0, read) and viewer.connectInput(0, output), "wire Read, RenderOutput and Viewer")
        take_path = os.path.join(photos, "img_000.jpg.v001.ntpz")
        require(app.saveProjectAs(take_path), "save the project as the take file")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "a viewer is up")
        yield ("sleep", SETTLE_MS)

        # The loupe's nodes are created out of the project but sit in the project's collection, which
        # getChildren() lists; the saved file below is what shows they are not part of the project.
        def node_names():
            return sorted(n.getScriptName() for n in app.getChildren()
                          if not n.getScriptName().startswith("Natron_Photo_Loupe_"))

        saved_serial = [0]
        viewer_knob_names = ("aInput", "bInput", "operation", "wipeCenter", "wipeAmount", "wipeAngle", "clipToFormat")

        def saved_project():
            """The text of project.yaml from a temporary save of the project as it is now."""
            saved_serial[0] += 1
            path = os.path.join(root, "saved%d.ntpz" % saved_serial[0])
            require(app.saveTempProject(path), "save a temporary copy of the project")
            with zipfile.ZipFile(path) as bundle:
                member = [n for n in bundle.namelist() if n.endswith("project.yaml")]
                require(len(member) == 1, "the bundle has one project.yaml (%r)" % bundle.namelist())
                return bundle.read(member[0]).decode("utf-8")

        def viewer_knob_lines(text):
            """The saved lines of the Viewer knobs the loupe changes; each knob is one `name: value` line."""
            return [line.strip() for line in text.splitlines()
                    if any(line.strip().startswith(name + ":") for name in viewer_knob_names)]

        def undo_state():
            """The Edit menu's Undo text and whether it is enabled: the project's undo history seen from the menu."""
            for act in gui.findChildren(QAction):
                menu = gt.menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    for a in menu.actions():
                        if a.text().lower().startswith("undo"):
                            return (a.text(), a.isEnabled())
            return None

        def viewer_samples():
            """Colours on a grid over the first visible viewer, from a screen grab, and its size."""
            visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
            if not visible:
                return [], None
            w = visible[0]
            origin = w.mapToGlobal(w.rect().topLeft())
            image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
            colours = []
            for iy in range(1, 10):
                for ix in range(1, 10):
                    x = origin.x() + w.width() * ix // 10
                    y = origin.y() + w.height() * iy // 10
                    if 0 <= x < image.width() and 0 <= y < image.height():
                        c = image.pixelColor(x, y)
                        colours.append((c.red(), c.green(), c.blue()))
            return colours, (w.width(), w.height())

        def viewer_dense_samples():
            """Colours every 3 px along three rows of the first visible viewer, and its size. A fixed grid can
            miss an image that covers only a narrow part of a wide, short view."""
            visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
            if not visible:
                return [], None
            w = visible[0]
            origin = w.mapToGlobal(w.rect().topLeft())
            image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
            colours = []
            for fy in (0.3, 0.5, 0.7):
                y = origin.y() + int(w.height() * fy)
                if not 0 <= y < image.height():
                    continue
                for dx in range(0, w.width(), 3):
                    x = origin.x() + dx
                    if 0 <= x < image.width():
                        c = image.pixelColor(x, y)
                        colours.append((c.red(), c.green(), c.blue()))
            return colours, (w.width(), w.height())

        def viewer_pixel(fx, fy):
            """The colour of the screen grab at fraction (fx, fy) of the first visible viewer, or None."""
            visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
            if not visible:
                return None
            w = visible[0]
            origin = w.mapToGlobal(w.rect().topLeft())
            image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
            x = origin.x() + int(w.width() * fx)
            y = origin.y() + int(w.height() * fy)
            if not (0 <= x < image.width() and 0 <= y < image.height()):
                return None
            c = image.pixelColor(x, y)
            return (c.red(), c.green(), c.blue())

        def near(a, b, tolerance=12):
            return a is not None and b is not None and max(abs(p - q) for p, q in zip(a, b)) <= tolerance

        def viewer_draws_image():
            """True when some grid colour differs from the viewer's background (its first grid sample, the
            margin around a fitted image), wherever the image sits in the view."""
            colours, _size = viewer_samples()
            if not colours:
                return False
            ground = colours[0]
            return any(max(abs(a - b) for a, b in zip(c, ground)) > 8 for c in colours)

        project_nodes = node_names()
        baseline_yaml = saved_project()
        baseline_undo = undo_state()
        require(baseline_undo is not None, "the Edit menu has an Undo action")
        project_input = viewer.getInput(0).getScriptName()
        previous_a = py_viewer.getAInput()
        previous_op = py_viewer.getCompositingOperator()
        wipe_op = NatronEngine.Natron.ViewerCompositingOperatorEnum.eViewerCompositingOperatorWipeUnder
        check(previous_op != wipe_op, "the wipe is off before the loupe opens")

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
        require(view is not None, "the grid exists")
        check(panel.isVisible() and any(w.isVisible() for w in gt.widgets_of("ViewerGL")),
              "the Library panel and a Viewer are visible at once (panel %r, ViewerGL %r)"
              % (panel.isVisible(), [w.isVisible() for w in gt.widgets_of("ViewerGL")]))
        model = view.model()
        view.window().activateWindow()
        view.setFocus()

        def row_of(name, take=-1):
            for r in range(model.rowCount()):
                i = model.index(r, 0)
                if model.data(i, FILE_NAME) == name and model.data(i, TAKE_ID) == take:
                    return r
            return -1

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

        def prop(name):
            return panel.property(name)

        def sources():
            return [str(s) for s in (prop("natronPhotoLibraryLoupeSources") or [])]

        def inputs():
            return [int(i) for i in (prop("natronPhotoLibraryLoupeInputs") or [])]

        def settled(cond):
            def safe():
                try:
                    return bool(cond())
                except Exception:
                    return False
            return safe

        def expect(cond, label, observed, timeout=15.0):
            ok = yield ("until", settled(cond), timeout)
            check(ok, "%s (observed %s, loupe error %r)" % (label, observed(), prop("natronPhotoLibraryLoupeError")))

        def loupe_groups():
            return [n for n in app.getChildren() if n.getScriptName().startswith("Natron_Photo_Loupe_")]

        def output_feed(group):
            """The node feeding group's Output, or None."""
            for child in group.getChildren():
                if child.getPluginID() == "Output":
                    return child.getInput(0)
            return None

        def untouched(label):
            check(node_names() == project_nodes, "%s: the project's node list is unchanged (%r)" % (label, node_names()))
            check(viewer.getInput(0) is not None and viewer.getInput(0).getScriptName() == project_input,
                  "%s: the project's own Viewer input is still %s" % (label, project_input))

        gt.section("rescan finds the take")
        action_named(gui, "Rescan").trigger()
        ok = yield ("until", lambda: model.data(model.index(row_of("img_000.jpg"), 0), TAKE_COUNT) == 1
                    and not prop("natronPhotoLibraryBusy")
                    and not prop("natronPhotoLibraryLoading"), 60.0)
        require(ok, "img_000 has one take")
        check(prop("natronPhotoLibraryLoupe") == 0, "the loupe is closed before anything is selected")

        # Anything the setup left for the auto-save lands first, so only the loupe can change the state below.
        yield ("sleep", (AUTOSAVE_DELAY_S + 2) * 1000)
        if gui.isWindowModified():
            require(app.saveProject(take_path), "save the project before the loupe opens")
            yield ("sleep", SETTLE_MS)
        check(not gui.isWindowModified(), "the project is saved before the loupe opens (title %r)" % gui.windowTitle())
        modified_before_loupe = gui.isWindowModified()

        gt.section("one image")
        first = row_of("img_000.jpg")
        second = row_of("img_001.jpg")
        third = row_of("img_002.jpg")
        before_loupe = viewer_pixel(0.5, 0.5)
        select([second])
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 1, "one tile opens the loupe",
                          lambda: prop("natronPhotoLibraryLoupe"))
        require(prop("natronPhotoLibraryLoupe") == 1 and len(inputs()) == 1,
                "the loupe is open on one image (loupe %r, sources %r, error %r)"
                % (prop("natronPhotoLibraryLoupe"), sources(), prop("natronPhotoLibraryLoupeError")))
        check(len(sources()) == 1 and sources()[0].startswith("read:") and sources()[0].endswith("img_001.jpg"),
              "it is a Read of img_001 (%r)" % sources())
        check(len(inputs()) == 1 and inputs()[0] != 0, "on a free Viewer input, not the project's (%r)" % inputs())
        check(py_viewer.getAInput() == (inputs() or [-1])[0], "that input is the Viewer's A (%d)" % py_viewer.getAInput())
        sizes = [str(s) for s in prop("natronPhotoLibraryLoupeSizes")]
        check(sizes == ["160x120"], "it has the image's own size (%r)" % sizes)
        check(py_viewer.getCompositingOperator() != wipe_op, "no wipe with one image")
        untouched("one image")
        ok = yield ("until", settled(lambda: viewer_draws_image() and not near(viewer_pixel(0.5, 0.5), before_loupe)), 30.0)
        yield ("sleep", SETTLE_MS)
        colours, view_size = viewer_samples()
        gl_state = [(w.isVisible(), w.width(), w.height()) for w in gt.widgets_of("ViewerGL")]
        check(ok, "the Viewer draws the image (ViewerGL widgets %r, view %r, %d grid samples, first %r, centre %r, %d distinct)"
              % (gl_state, view_size, len(colours), colours[:1], gt.viewer_centre_colour(), len(set(colours))))
        image_a = viewer_pixel(0.5, 0.5)
        # The Viewer's fit leaves a 2% margin around the image, so the top and bottom samples sit inside it.
        outside = [viewer_pixel(0.03, 0.5), viewer_pixel(0.97, 0.5), viewer_pixel(0.5, 0.01), viewer_pixel(0.5, 0.99)]
        check(image_a is not None and not near(image_a, before_loupe) and all(o is not None and not near(o, image_a) for o in outside),
              "the viewer shows img_001 and outside it is not the image's colour (before %r, image %r, outside left/right/top/bottom %r)"
              % (before_loupe, image_a, outside))
        gt.shot("photo-library-loupe.png")

        gt.section("stepping with the arrow keys")
        press(Qt.Key_Right)
        yield from expect(lambda: len(sources()) == 1 and sources()[0].endswith("img_002.jpg"),
                          "Right moves the loupe to img_002", sources)
        check(prop("natronPhotoLibraryLoupe") == 1 and py_viewer.getAInput() == (inputs() or [-1])[0], "still one image, on A")
        sizes = [str(s) for s in prop("natronPhotoLibraryLoupeSizes")]
        check(sizes == ["200x100"], "img_002 shows at its own size (%r)" % sizes)
        ok = yield ("until", settled(lambda: not near(viewer_pixel(0.5, 0.5), image_a)), 30.0)
        image_b = viewer_pixel(0.5, 0.5)
        check(ok and image_b is not None, "img_002 draws in a colour of its own (img_001 %r, img_002 %r)" % (image_a, image_b))
        untouched("stepping")

        gt.section("Esc")
        press(Qt.Key_Escape)
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and py_viewer.getAInput() == previous_a,
                          "Esc closes the loupe and A is back",
                          lambda: "loupe %r, A %d" % (prop("natronPhotoLibraryLoupe"), py_viewer.getAInput()))
        check(not view.selectionModel().hasSelection(), "Esc clears the selection")
        check(py_viewer.getCompositingOperator() == previous_op, "the wipe setting is back")
        untouched("Esc")

        gt.section("a take")
        select([first])
        press(Qt.Key_Space)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT + 1, "Space expands the stack", lambda: model.rowCount())
        take_row = row_of("img_000.jpg", model.data(model.index(first + 1, 0), TAKE_ID))
        require(take_row >= 0, "the take tile is listed")
        select([take_row])
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 1, "the take tile opens the loupe",
                          lambda: prop("natronPhotoLibraryLoupe"))
        check(len(sources()) == 1 and sources()[0].startswith("take:") and ".v001.ntpz#" in sources()[0],
              "it shows the take's project file (%r)" % sources())
        check(len(sources()) == 1 and sources()[0].split("#")[-1].startswith("RenderOutput"), "through the RenderOutput (%r)" % sources())
        sizes = [str(s) for s in prop("natronPhotoLibraryLoupeSizes")]
        check(sizes == ["96x64"], "at the image's size (%r)" % sizes)
        check(py_viewer.getAInput() == (inputs() or [-1])[0], "on the Viewer's A")
        groups = loupe_groups()
        feed = output_feed(groups[0]) if len(groups) == 1 else None
        check(feed is not None and feed.getPluginID() == "Crop" and feed.getInput(0) is not None
              and feed.getInput(0).getScriptName().startswith("RenderOutput"),
              "the take's group feeds its Output through a Crop of the RenderOutput (%r, %r)"
              % ([g.getScriptName() for g in groups], feed and feed.getPluginID()))
        ok = yield ("until", settled(viewer_draws_image), 30.0)
        yield ("sleep", SETTLE_MS)
        take_colour = viewer_pixel(0.5, 0.5)
        take_outside = [viewer_pixel(0.03, 0.5), viewer_pixel(0.97, 0.5), viewer_pixel(0.5, 0.01), viewer_pixel(0.5, 0.99)]
        check(ok and take_colour is not None and all(o is not None and not near(o, take_colour) for o in take_outside),
              "the take's Read repeats its edges, yet outside the take's format is not its colour (image %r, outside %r)"
              % (take_colour, take_outside))
        untouched("take")
        press(Qt.Key_Escape)
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and py_viewer.getAInput() == previous_a,
                          "Esc closes the take loupe", lambda: prop("natronPhotoLibraryLoupe"))
        select([take_row])
        press(Qt.Key_Space)
        yield from expect(lambda: model.rowCount() == IMAGE_COUNT, "the stack collapses", lambda: model.rowCount())
        press(Qt.Key_Escape)
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0, "the loupe is closed", lambda: prop("natronPhotoLibraryLoupe"))
        first = row_of("img_000.jpg")
        second = row_of("img_001.jpg")
        third = row_of("img_002.jpg")

        gt.section("an image that has a take")
        select([first])
        yield from expect(lambda: len(sources()) == 1 and sources()[0].startswith("take:") and ".v001.ntpz#" in sources()[0],
                          "the collapsed img_000 row shows its take", sources)
        check(len(inputs()) == 1 and py_viewer.getAInput() == inputs()[0], "on the Viewer's A")
        untouched("collapsed image with a take")
        press(Qt.Key_Escape)
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and py_viewer.getAInput() == previous_a,
                          "Esc closes it", lambda: prop("natronPhotoLibraryLoupe"))

        gt.section("two images")
        select([second, third])
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 2, "two tiles open the compare",
                          lambda: prop("natronPhotoLibraryLoupe"))
        ins = inputs()
        check(len(ins) == 2 and ins[0] != ins[1] and 0 not in ins, "on two free Viewer inputs (%r)" % ins)
        check(len(ins) == 2 and py_viewer.getAInput() == ins[0] and py_viewer.getBInput() == ins[1],
              "A and B are the two images (A %d, B %d)" % (py_viewer.getAInput(), py_viewer.getBInput()))
        check(py_viewer.getCompositingOperator() == wipe_op, "the wipe is on")
        check(len(sources()) == 2 and sources()[0].endswith("img_001.jpg") and sources()[1].endswith("img_002.jpg"),
              "A is img_001 and B is img_002 (%r)" % sources())
        untouched("two images")

        def compare_shows_both():
            colours, _size = viewer_dense_samples()
            return any(near(c, image_a) for c in colours) and any(near(c, image_b) for c in colours)

        yield ("until", settled(compare_shows_both), 20.0)
        yield ("sleep", SETTLE_MS)
        compare_colours, compare_size = viewer_dense_samples()
        check(any(near(c, image_a) for c in compare_colours),
              "the compare shows img_001's colour %r (view %r, %d samples, %d distinct: %r)"
              % (image_a, compare_size, len(compare_colours), len(set(compare_colours)), sorted(set(compare_colours))[:8]))
        check(any(near(c, image_b) for c in compare_colours),
              "the compare shows img_002's colour %r (view %r, %d samples, %d distinct: %r)"
              % (image_b, compare_size, len(compare_colours), len(set(compare_colours)), sorted(set(compare_colours))[:8]))
        gt.shot("photo-library-compare.png")
        open_yaml = saved_project()
        check("Natron_Photo_Loupe" not in open_yaml, "a save with the compare open names no loupe node")
        check(viewer_knob_lines(open_yaml) == viewer_knob_lines(baseline_yaml),
              "a save with the compare open keeps the Viewer's A, B, operation, wipe and clip knobs as they were")

        gt.section("a third selection")
        select([first, second, third])
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 1, "three tiles go back to one image",
                          lambda: prop("natronPhotoLibraryLoupe"))
        check(py_viewer.getCompositingOperator() != wipe_op, "the wipe is off again")
        check(py_viewer.getAInput() == (inputs() or [-1])[0], "the one image is on A")
        untouched("three tiles")

        gt.section("clearing the selection")
        view.clearSelection()
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and py_viewer.getAInput() == previous_a,
                          "an empty selection restores the Viewer",
                          lambda: "loupe %r, A %d" % (prop("natronPhotoLibraryLoupe"), py_viewer.getAInput()))
        check(py_viewer.getCompositingOperator() == previous_op, "the wipe setting is back")
        untouched("cleared")
        check(undo_state() == baseline_undo,
              "opening the compare and closing the loupe added no undo entry (before %r, now %r)" % (baseline_undo, undo_state()))
        # A save stops a pending auto-save, so this runs before the last temporary save.
        gt.section("the project stays saved")
        yield ("sleep", (AUTOSAVE_DELAY_S + 2) * 1000)
        check(gui.isWindowModified() == modified_before_loupe,
              "opening and closing the loupe leaves the window unmodified (before %r, now %r, title %r)"
              % (modified_before_loupe, gui.isWindowModified(), gui.windowTitle()))
        autosave_delay.set(previous_autosave_delay)

        check(viewer_knob_lines(saved_project()) == viewer_knob_lines(baseline_yaml), "the Viewer's knobs save as they did before the loupe")

        gt.section("a Viewer with no inputs")

        def live_inputs():
            return "A %d, B %d" % (py_viewer.getAInput(), py_viewer.getBInput())

        viewer.disconnectInput(0)
        for name in ("aInput", "bInput"):
            param = viewer.getParam(name)
            require(param is not None, "the Viewer has the %s knob" % name)
            param.set(-1)
        yield from expect(lambda: viewer.getInput(0) is None and py_viewer.getAInput() == -1 and py_viewer.getBInput() == -1,
                          "the Viewer has no input and shows none on A or B", live_inputs)
        select([second])
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 1 and py_viewer.getAInput() == (inputs() or [-2])[0],
                          "one tile opens the loupe on the empty Viewer's A", live_inputs)
        press(Qt.Key_Escape)
        yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and py_viewer.getAInput() == -1 and py_viewer.getBInput() == -1,
                          "Esc leaves the empty Viewer with no A and no B", live_inputs)

        gt.section("a camera raw file")
        fixture = os.path.join(gt.FIXTURES, "raw", RAW_FIXTURE)
        # A checkout without Git LFS has pointer files, which no reader decodes.
        if not (os.path.exists(fixture) and os.path.getsize(fixture) > (1 << 20)):
            report("SKIP the camera raw section: %s is not checked out" % fixture)
        else:
            raws = os.path.join(root, "raws")
            os.makedirs(raws, exist_ok=True)
            if not os.path.exists(os.path.join(raws, RAW_FIXTURE)):
                shutil.copyfile(fixture, os.path.join(raws, RAW_FIXTURE))
            yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                    lambda d: d.findChild(QListWidget, "photoImportSources").addItem(raws))
            ok = yield ("until", lambda: panel.property("natronPhotoLibraryRows") == IMAGE_COUNT + 1
                        and not panel.property("natronPhotoLibraryBusy")
                        and not panel.property("natronPhotoLibraryLoading"), 120.0)
            require(ok and row_of(RAW_FIXTURE) >= 0, "the grid lists the raw file (%r rows)" % panel.property("natronPhotoLibraryRows"))
            select([row_of(RAW_FIXTURE)])
            yield from expect(lambda: len(sources()) == 1 and sources()[0].startswith("read:") and sources()[0].endswith(RAW_FIXTURE),
                              "the raw tile opens the loupe on a Read of it", sources, timeout=60.0)
            groups = loupe_groups()
            require(len(groups) == 1, "one loupe group (%r)" % [g.getScriptName() for g in groups])
            chain = []
            node = output_feed(groups[0])
            check(node is not None and node.getPluginID() == "Crop", "the raw's group feeds its Output through a Crop (%r)"
                  % (node and node.getPluginID()))
            node = node.getInput(0) if node is not None else None
            while node is not None and node.getPluginID() != "Read":
                chain.insert(0, node.getPluginID())
                node = node.getInput(0)
            # A neural demosaic and the denoise preference change the chain; this run has neither.
            check(node is not None and chain == DEVELOP_CHAIN,
                  "the Crop is fed by the Develop RAW chain under the Read (%r, from %r)" % (chain, node and node.getPluginID()))
            press(Qt.Key_Escape)
            yield from expect(lambda: prop("natronPhotoLibraryLoupe") == 0 and not loupe_groups(),
                              "Esc closes the raw loupe and removes its group", lambda: prop("natronPhotoLibraryLoupe"))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
