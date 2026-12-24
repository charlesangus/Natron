"""Checks the default take of a camera raw image: the develop graph, the bake Write and Paste Develop.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/photo_raw_take.py

Asserts, with two copies of the CR2 fixture imported into a new catalog:
  - double-clicking the first raw tile creates and opens its main take, whose graph has exactly one
    each of Read, RawPrepare, RawTemperature, RawHighlights, RawDemosaic, DenoiseProfiled, Switch,
    RawInputColor, RawColorCalibration, Write, StillsCrop, StillsOrient, RenderOutput and Viewer, all with their
    default script names, and at most one RawNeuralDenoise (none leaves the Switch's input 2 empty);
  - the wiring Read > RawPrepare > RawTemperature > RawHighlights > RawDemosaic > Switch
    (input 0 straight, 1 through DenoiseProfiled, 2 through RawNeuralDenoise from RawHighlights) >
    RawInputColor > RawColorCalibration > Write > StillsCrop > StillsOrient > RenderOutput > Viewer;
  - the crop has Sets Project Format off;
  - the Switch's which is 0; the Write has Read Back on, its file is <image>.v001.develop.exr and its
    Render button is enabled;
  - the project frame range is 1-1 and the project format is the size the Switch
    outputs, which is the size RawPrepare outputs;
  - Copy Develop from that take and Paste Develop onto the second raw image write a take whose
    bake file names the second image, while the source take keeps naming the first.

Shot: photo-raw-take.png (the opened take's node graph).
"""
import os
import re
import shutil
import sys
import traceback
import zipfile

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
TAKE_TIMEOUT_S = 120.0
SETTLE_MS = 500
WATCHDOG_S = 360
RAW_FIXTURE = "canon-eos-5d-mark-iii.cr2"
FIRST = "raw_a.cr2"
SECOND = "raw_b.cr2"
BAKE_SUFFIX = ".v001.develop.exr"

ROLE_BASE = 0x0100 + 1
IMAGE_ID, TAKE_ID, FILE_NAME, _PATH, _THUMB, RATING, PICK, LABEL, _MISSING, _SIDECAR, TAKE_COUNT, TAKE_NAME = range(ROLE_BASE, ROLE_BASE + 12)

try:
    import NatronGui
    from PySide6.QtCore import QEvent, QItemSelectionModel, Qt, QTimer
    from PySide6.QtGui import QAction, QKeyEvent
    from PySide6.QtWidgets import QApplication, QGraphicsView, QListView, QListWidget, QMessageBox, QWidget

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
        library = gui.findChild(QWidget, "photoLibraryMenu")
        candidates = (list(library.actions()) if library is not None else []) + list(gui.findChildren(QAction))
        for a in candidates:
            if a.text().replace("&", "").split("\t")[0] == text:
                return a
        return None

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

    def nodes_of(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def input_name(node, index):
        """The script name of the node wired to node's input, or None."""
        if node is None:
            return None
        source = node.getInput(index)
        return source.getScriptName() if source is not None else None

    def project_format_size():
        fmt = app.getProjectParam("outputFormat")
        text = str(fmt.getOption(fmt.getValue()))
        found = re.findall(r"(\d+)x(\d+)", text)
        return (int(found[-1][0]), int(found[-1][1])) if found else None, text

    def steps():
        ok = yield ("until", graph_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        fixture = os.path.join(gt.FIXTURES, "raw", RAW_FIXTURE)
        # A checkout without Git LFS has pointer files, which no reader decodes.
        if not (os.path.exists(fixture) and os.path.getsize(fixture) > (1 << 20)):
            report("SKIP the raw take checks: %s is not checked out" % fixture)
            return

        root = os.path.join(gt.OUT, "photo_raw_take")
        photos = os.path.join(root, "photos")
        os.makedirs(photos, exist_ok=True)
        for name in sorted(os.listdir(photos)):
            os.remove(os.path.join(photos, name))
        for name in (FIRST, SECOND):
            shutil.copyfile(fixture, os.path.join(photos, name))
        catalog_path = os.path.join(root, "library.ntcat")
        if os.path.exists(catalog_path):
            os.remove(catalog_path)

        def image(name):
            return os.path.join(photos, name)

        def take_file(name):
            return image(name) + ".v001.ntpz"

        gt.section("import")
        panel = hold(gui.findChild(QWidget, "photoLibraryPanel"))
        require(panel is not None, "the Library panel exists")
        new_catalog = hold(action_named(gui, "New Catalog..."))
        import_photos = hold(action_named(gui, "Import Photos..."))
        require(new_catalog is not None and import_photos is not None, "the Library menu has the catalog actions")

        def prop(name):
            return panel.property(name)

        def idle():
            return not prop("natronPhotoLibraryBusy") and not prop("natronPhotoLibraryLoading")

        yield from gt.run_modal(new_catalog, "PhotoCatalogDialog", gt.fill_file_dialog(catalog_path))
        yield ("sleep", SETTLE_MS)
        require(prop("natronPhotoLibraryCatalog") == catalog_path, "the catalog is open")
        yield from gt.run_modal(import_photos, "PhotoImportDialog",
                                lambda d: d.findChild(QListWidget, "photoImportSources").addItem(photos))
        ok = yield ("until", lambda: prop("natronPhotoLibraryRows") == 2 and idle(), 120.0)
        require(ok, "the grid reaches 2 rows (%r)" % prop("natronPhotoLibraryRows"))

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

        def select(name):
            sel = view.selectionModel()
            sel.clearSelection()
            index = model.index(row_of(name), 0)
            sel.select(index, QItemSelectionModel.Select)
            sel.setCurrentIndex(index, QItemSelectionModel.NoUpdate)

        require(row_of(FIRST) >= 0 and row_of(SECOND) >= 0, "the grid lists both raw images")

        gt.section("open the main take")

        def discard_save_prompt():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and "Save changes" in box.text():
                discard = box.button(QMessageBox.StandardButton.Discard)
                if discard is not None:
                    discard.click()

        discard_timer = QTimer()
        discard_timer.timeout.connect(discard_save_prompt)
        discard_timer.start(200)
        select(FIRST)
        yield ("sleep", SETTLE_MS)
        view.doubleClicked.emit(model.index(row_of(FIRST), 0))
        ok = yield ("until", lambda: "%s - main - v001" % FIRST in gui.windowTitle(), TAKE_TIMEOUT_S)
        discard_timer.stop()
        require(ok, "the double-click opens the raw's main take (title %r; status %r)"
                % (gui.windowTitle(), prop("natronPhotoLibraryMessage")))
        check(os.path.exists(take_file(FIRST)), "the main take's v001 is on disk")

        ok = yield ("until", settled(lambda: all(len(nodes_of(p)) >= 1 for p in ("Read", "RawPrepare", "Write", "Viewer"))
                                     and len(nodes_of("StillsCrop")) == 1), TAKE_TIMEOUT_S)
        require(ok, "the take's graph is built (%r)" % sorted(n.getScriptName() for n in app.getChildren()))

        gt.section("nodes")
        for plugin_id in ("Read", "RawPrepare", "RawTemperature", "RawHighlights", "RawDemosaic", "DenoiseProfiled",
                          "Switch", "RawInputColor", "RawColorCalibration", "Write", "StillsCrop", "StillsOrient", "RenderOutput",
                          "Viewer"):
            found = nodes_of(plugin_id)
            check(len(found) == 1, "exactly one %s (%r)" % (plugin_id, [n.getScriptName() for n in found]))
        neural_nodes = nodes_of("RawNeuralDenoise")
        check(len(neural_nodes) <= 1, "at most one RawNeuralDenoise (%r)" % [n.getScriptName() for n in neural_nodes])
        if not neural_nodes:
            report("NOTE RawNeuralDenoise could not be created in this build; input 2 of the Switch must be empty")

        def name(node):
            return node.getScriptName() if node is not None else None

        def only(plugin_id):
            found = nodes_of(plugin_id)
            return found[0] if len(found) == 1 else None

        read = only("Read")
        prepare = only("RawPrepare")
        temperature = only("RawTemperature")
        highlights = only("RawHighlights")
        demosaic = only("RawDemosaic")
        profiled = only("DenoiseProfiled")
        neural = neural_nodes[0] if len(neural_nodes) == 1 else None
        denoise = only("Switch")
        input_color = only("RawInputColor")
        calibration = only("RawColorCalibration")
        bake = only("Write")
        crop = only("StillsCrop")
        orient = only("StillsOrient")
        render_output = only("RenderOutput")
        viewer = only("Viewer")
        require(None not in (read, prepare, temperature, highlights, demosaic, profiled, denoise, input_color,
                             calibration, bake, crop, orient, render_output, viewer), "every node of the graph is found")
        check(name(crop) not in ("crop",) and name(denoise) != "denoise" and name(bake) != "developBake",
              "the take's nodes keep their default names (%r, %r, %r)" % (name(crop), name(denoise), name(bake)))

        gt.section("wiring")

        wiring = [
            ("RawPrepare reads the Read", input_name(prepare, 0), name(read)),
            ("RawTemperature reads RawPrepare", input_name(temperature, 0), name(prepare)),
            ("RawHighlights reads RawTemperature", input_name(highlights, 0), name(temperature)),
            ("RawDemosaic reads RawHighlights", input_name(demosaic, 0), name(highlights)),
            ("DenoiseProfiled reads RawDemosaic", input_name(profiled, 0), name(demosaic)),
            ("the Switch's input 0 is RawDemosaic", input_name(denoise, 0), name(demosaic)),
            ("the Switch's input 1 is DenoiseProfiled", input_name(denoise, 1), name(profiled)),
            ("RawInputColor reads the Switch", input_name(input_color, 0), name(denoise)),
            ("RawColorCalibration reads RawInputColor", input_name(calibration, 0), name(input_color)),
            ("the bake Write reads RawColorCalibration", input_name(bake, 0), name(calibration)),
            ("the crop reads the bake Write", input_name(crop, 0), name(bake)),
            ("StillsOrient reads the crop", input_name(orient, 0), name(crop)),
            ("RenderOutput reads StillsOrient", input_name(render_output, 0), name(orient)),
            ("the Viewer reads RenderOutput", input_name(viewer, 0), name(render_output)),
        ]
        for label, actual, expected in wiring:
            check(actual == expected and expected is not None, "%s (%r)" % (label, actual))
        if neural is not None:
            check(input_name(neural, 0) == name(highlights), "RawNeuralDenoise reads RawHighlights (%r)" % input_name(neural, 0))
            check(input_name(denoise, 2) == name(neural), "the Switch's input 2 is RawNeuralDenoise (%r)" % input_name(denoise, 2))
        else:
            check(input_name(denoise, 2) is None, "the Switch's input 2 is empty (%r)" % input_name(denoise, 2))

        gt.section("denoise and bake")
        check(denoise.getParam("which").getValue() == 0, "the Switch which is 0 (%r)" % denoise.getParam("which").getValue())
        check(bool(bake.getParam("readBack").getValue()), "the bake Write has Read Back on")
        bake_file = str(bake.getParam("filename").getValue())
        check(bake_file.endswith(FIRST + BAKE_SUFFIX), "the bake Write writes <image>.v001.develop.exr (%r)" % bake_file)
        render_button = bake.getParam("render")
        check(render_button is not None and render_button.getIsEnabled(), "the Write's Render button is enabled")
        read_file = str(read.getParam("filename").getValue())
        check(read_file.endswith(FIRST), "the Read reads the first raw image (%r)" % read_file)

        gt.section("crop")
        check(not bool(crop.getParam("setsProjectFormat").getValue()), "the crop has Sets Project Format off")
        margins = [crop.getParam(n).getValue() for n in ("marginLeft", "marginRight", "marginTop", "marginBottom")]
        check(margins == [0, 0, 0, 0] and crop.getParam("rotation").getValue() == 0,
              "the crop starts with no margins and no rotation (%r)" % (margins,))

        gt.section("project settings")
        frame_range = app.getProjectParam("frameRange")
        span = (frame_range.getValue(0), frame_range.getValue(1))
        check(span == (1, 1), "the project frame range is 1-1 (%r)" % (span,))
        fmt = prepare.getOutputFormat(app.timelineGetTime(), 0)
        prepare_size = (fmt.width(), fmt.height())
        project_size, project_text_entry = project_format_size()
        check(prepare_size[0] > 0 and prepare_size[1] > 0, "RawPrepare reports an output format (%r)" % (prepare_size,))
        denoise_format = denoise.getOutputFormat(app.timelineGetTime(), 0)
        denoise_size = (denoise_format.width(), denoise_format.height())
        check(denoise_size == prepare_size, "the Switch keeps RawPrepare's size (Switch %r, RawPrepare %r)" % (denoise_size, prepare_size))
        check(project_size == denoise_size, "the project format is the Switch's output format (project %r from %r, Switch %r)"
              % (project_size, project_text_entry, denoise_size))

        yield ("sleep", 1000)
        gt.shot("photo-raw-take.png")

        gt.section("copy and paste develop")
        modifiers = Qt.ControlModifier | Qt.ShiftModifier

        def develop_keys(key, letter):
            view.setFocus()
            override = QKeyEvent(QEvent.ShortcutOverride, key, modifiers)
            QApplication.sendEvent(view, override)
            check(override.isAccepted(), "the grid takes Ctrl+Shift+%s before any shortcut" % letter)
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyPress, key, modifiers))
            QApplication.sendEvent(view, QKeyEvent(QEvent.KeyRelease, key, modifiers))

        ok = yield ("until", settled(lambda: takes_of(FIRST) == 1 and idle()), 60.0)
        check(ok, "the first image shows its take (%r)" % takes_of(FIRST))
        view.window().activateWindow()
        select(FIRST)
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_C, "C")
        ok = yield ("until", lambda: prop("natronPhotoLibraryCopiedDevelop") == take_file(FIRST), POLL_TIMEOUT_S)
        require(ok, "the first take is copied (%r)" % prop("natronPhotoLibraryCopiedDevelop"))

        select(SECOND)
        yield ("sleep", SETTLE_MS)
        develop_keys(Qt.Key_V, "V")
        ok = yield ("until", settled(lambda: os.path.exists(take_file(SECOND)) and takes_of(SECOND) == 1 and idle()), 120.0)
        require(ok, "Paste Develop writes the second image's take (report %r, message %r)"
                % (prop("natronPhotoLibraryPasteReport"), prop("natronPhotoLibraryMessage")))
        check(not prop("natronPhotoLibraryPasteReport"), "nothing was skipped (%r)" % prop("natronPhotoLibraryPasteReport"))
        pasted = project_text(take_file(SECOND))
        check(SECOND + BAKE_SUFFIX in pasted, "the pasted take's bake file names the second image")
        check(FIRST not in pasted, "the pasted take no longer names the first image")
        source = project_text(take_file(FIRST))
        check(FIRST + BAKE_SUFFIX in source and SECOND not in source, "the source take still names only the first image")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
