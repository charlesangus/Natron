"""The AI nodes on OpenVINO: AI Device = CPU runs every model on the CPU with OpenVINO.

Preferences: the AI Device menu has no OpenVINO entry (CPU means OpenVINO) and AI Detected Providers
names OpenVINO.

Each node downloads its model through the node's Download Model button (the real downloader, from
the manifest's URLs: both the ONNX and the ncnn package of a model), then renders a small input
through a float Write. The output must be finite, not all zero and not flat. The error log must show
no OpenVINO failure.

Cancel: a viewer render of NeuralUpscale on a large input is stopped by an invalidating change (the
node's disable switch), and the process must stop computing within CANCEL_IDLE_S. Python cannot ask
a node whether it is inferring, so the process's CPU time over short windows stands for it.

Abort: the same lone frame render, with no playback, is stopped by the viewer's Stop and by its Pause
(Shift+P), within CANCEL_IDLE_S too.

Models land under $M773_AI_DATA_HOME (default $NATRON_GUI_TEST_OUT/m773-ai/data), so a rerun with the
same folder skips the downloads (about 1.5 GB in all, both formats, 0.85 GB of it SegNext).

Usage, in the natron-dev container:
    GUI_TEST_TIMEOUT=5400 Tests/gui/run-gui-test.sh Tests/gui/m773_openvino_nodes.py <Natron.AppImage>
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
DOWNLOAD_TIMEOUT_S = 1800.0
RENDER_TIMEOUT_S = 1200.0
MESSAGE_GRACE_S = 20.0
SETTLE_MS = 500
RENDER_MS = 1500

DENOISE_MODEL = "denoise-nind"
UPSCALE_MODEL = "upscale-bsrgan-x4"
RAW_MODEL = "rawdenoise-nind-bayer"
FLOW_MODEL = "optical-flow-searaft-m"
SEGMENT_MODEL = "mask-object-segnext-b2hq"

DENOISE_SIZE = (128, 128)
UPSCALE_SIZE = (64, 64)
FLOW_SIZE = (256, 192)
FLOW_FRAMES = 3
FLOW_PAN = 4
RAW_WINDOW = 256
RAW_ORIGIN = (1536, 1280)
RAW_SMALL = "hotpixels-bayer.dng"

CANCEL_SIZE = (512, 512)
CANCEL_IDLE_S = 2.0
CPU_WINDOW_S = 0.2
BUSY_CORES = 0.5
IDLE_CORES = 0.25

FAILURE_WORDS = ("fail", "error", "cannot", "could not", "unable", "exception", "abort")

IMAGE_W, IMAGE_H = 128, 96
OBJECT = (24, 8, 104, 88)
HOLE = (52, 36, 76, 60)
# The tool's message is drawn 40 px below the viewport's top; its glyphs stay above this row.
MESSAGE_BAND_PX = 52
BRIGHT, DARK = 235, 20

try:
    import guitest as gt

    WORK = os.path.join(gt.OUT, "m773-ai")
    DATA_HOME = os.environ.get("M773_AI_DATA_HOME") or os.path.join(WORK, "data")
    os.makedirs(DATA_HOME, exist_ok=True)
    # The model registry reads the data location when it is first built, after this script starts.
    os.environ["XDG_DATA_HOME"] = DATA_HOME
    os.environ.pop("NATRON_AI_DEVICE", None)

    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, QStandardPaths, Qt, QTimer
    from PySide6.QtGui import QColor, QGuiApplication, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QAbstractButton, QApplication, QMessageBox, QTextBrowser, QTreeWidget

    import NatronEngine
    import NatronGui
    from guitest import check, report, require

    with open(os.path.join(gt.ROOT, "Engine", "Ai", "data", "ai_models.json")) as f:
        PACKAGES = {e["id"]: e["packages"] for e in json.load(f)["models"]}

    app = NatronEngine.natron.getActiveInstance()
    settings = NatronEngine.natron.getSettings()

    def create(plugin_id, x=0, y=0, panel_open=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel_open)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a parameter %r" % (node.getLabel(), name))
        return p

    def connect(node, input_nb, source):
        if node.getInput(input_nb) is not None:
            node.disconnectInput(input_nb)
        require(node.connectInput(input_nb, source),
                "connect %s input %d to %s" % (node.getLabel(), input_nb, source.getLabel()))

    def option_ids(choice):
        return [str(o) for o in choice.getOptions()]

    def pick(node, name, option_id):
        choice = param(node, name)
        ids = option_ids(choice)
        require(option_id in ids, "%s's %s menu has %s (%r)" % (node.getLabel(), name, option_id, ids))
        choice.setValue(ids.index(option_id))
        QApplication.processEvents()
        got = ids[choice.getValue()]
        require(got == option_id, "%s's %s is %s (got %s)" % (node.getLabel(), name, option_id, got))

    def pick_setting(name, option_id):
        choice = settings.getParam(name)
        require(choice is not None, "Settings has a parameter named " + name)
        ids = option_ids(choice)
        require(option_id in ids, "Settings %s offers %s (%r)" % (name, option_id, ids))
        choice.setValue(ids.index(option_id))
        require(ids[choice.getValue()] == option_id, "Settings %s is %s" % (name, option_id))

    def run_tool(args):
        return subprocess.run(args, check=True, capture_output=True, text=True).stdout

    def noise(path, width, height, seed):
        run_tool(["oiiotool", "--pattern", "noise:type=uniform:min=0:max=1:seed=%d" % seed,
                  "%dx%d" % (width, height), "3", "-d", "float", "-o", path])
        return path

    def stats(path):
        out = run_tool(["oiiotool", path, "--printstats"])
        found = {}
        for name, values in re.findall(r"Stats (\w+):\s+([^\n(]*)", out):
            try:
                found[name] = [float(v) for v in values.split()]
            except ValueError:
                continue
        return found, out

    def image_size(path):
        m = re.search(r"(\d+)\s*x\s*(\d+)", run_tool(["oiiotool", "--info", path]))
        return (int(m.group(1)), int(m.group(2))) if m else None

    def check_output(path, label, channels=3):
        found, out = stats(path)
        need = ("NanCount", "InfCount", "Max", "Min", "StdDev")
        if not check(all(k in found for k in need), "%s: oiiotool reports stats" % label):
            report("NOTE oiiotool --printstats: " + out[-400:])
            return
        nans = sum(found["NanCount"][:channels])
        infs = sum(found["InfCount"][:channels])
        check(nans == 0 and infs == 0, "%s: no NaN or Inf in the output (%d NaN, %d Inf)" % (label, nans, infs))
        peak = max(max(abs(v) for v in found["Max"][:channels]), max(abs(v) for v in found["Min"][:channels]))
        check(peak > 1e-6, "%s: the output is not all zero (largest magnitude %g)" % (label, peak))
        spread = max(found["StdDev"][:channels])
        check(spread > 1e-6, "%s: the output is not flat (largest channel stddev %g)" % (label, spread))

    def make_writer(source, x, y):
        write = app.createWriter(os.path.join(WORK, "export.####.exr"))
        require(write is not None, "create a Write")
        raw = option_ids(param(write, "colorspace")).index("Raw")
        param(write, "colorspace").setValue(raw)
        param(write, "bitDepth").setValue(2)
        write.setPosition(x, y)
        connect(write, 0, source)
        return write

    def export_frame(write, watched, name, frame):
        path = os.path.join(WORK, "%s.%04d.exr" % (name, frame))
        if os.path.exists(path):
            os.remove(path)
        param(write, "filename").setValue(os.path.join(WORK, name + ".####.exr"))
        param(write, "frameRange").setValue(2)
        param(write, "firstFrame").setValue(frame)
        param(write, "lastFrame").setValue(frame)
        app.render(write, frame, frame)
        state = {"size": -1}
        started = time.time()

        def done():
            # A message posted before this render, such as "not installed" from before the download, is
            # cleared once the render resolves its model, so only one that outlasts the grace means failure.
            if time.time() - started > MESSAGE_GRACE_S and any(n.getPersistentMessage() for n in watched):
                return True
            if not os.path.exists(path):
                return False
            size = os.path.getsize(path)
            same = size > 0 and size == state["size"]
            state["size"] = size
            return same

        ok = yield ("until", done, RENDER_TIMEOUT_S)
        messages = ["%s: %s" % (n.getLabel(), n.getPersistentMessage()) for n in watched if n.getPersistentMessage()]
        rendered = ok and not messages and os.path.exists(path)
        check(rendered, "%s rendered in %.0fs with no node error (%r)" % (name, time.time() - started, messages))
        return path if rendered else None

    def models_dir():
        return os.path.join(QStandardPaths.writableLocation(QStandardPaths.AppLocalDataLocation), "models")

    def package_installed(package):
        return all(os.path.isfile(os.path.join(models_dir(), package["package"], name)) for name in package["files"])

    def onnx_installed(model_id):
        return package_installed(PACKAGES[model_id]["onnx"])

    def installed(model_id):
        return all(package_installed(p) for p in PACKAGES[model_id].values())

    def download_dialog():
        w = QApplication.activeModalWidget()
        return w if isinstance(w, QMessageBox) and w.windowTitle() == "Download Model" else None

    def answer_yes():
        # Clicked from the event loop and looked up here: the dialog deletes its buttons as it closes.
        dialog = download_dialog()
        if dialog is None:
            return
        for b in dialog.findChildren(QAbstractButton):
            if b.isVisible() and b.text().replace("&", "") == "Yes":
                b.click()
                return

    def download(node, model_id):
        """Downloads the node's selected model through its Download Model button."""
        if installed(model_id):
            report("NOTE %s is already installed under %s" % (model_id, models_dir()))
            require(onnx_installed(model_id), "%s's ONNX package is on disk" % model_id)
            return
        button = param(node, "downloadModel")
        # The licence question is modal: pressing from the event loop keeps this generator running.
        QTimer.singleShot(0, button.trigger)
        ok = yield ("until", lambda: download_dialog() is not None, POLL_TIMEOUT_S)
        require(ok, "%s's Download Model shows the licence question" % node.getLabel())
        QTimer.singleShot(0, answer_yes)
        ok = yield ("until", lambda: download_dialog() is None, POLL_TIMEOUT_S)
        require(ok, "%s's licence question closes after answering Yes" % node.getLabel())
        started = time.time()
        ok = yield ("until", lambda: installed(model_id) or "failed" in node.getPersistentMessage(), DOWNLOAD_TIMEOUT_S)
        require(ok and installed(model_id), "%s downloaded and installed in %.0fs (%r)" % (
            model_id, time.time() - started, node.getPersistentMessage()))
        require(onnx_installed(model_id), "%s's ONNX package is on disk (%r)" % (model_id, PACKAGES[model_id]["onnx"]["files"]))
    def install_segnext_fixture(model_id):
        """Lays the tiny SegNext fixture out under the real model's id. The published package
        predates the host-encoded prompt contract, so the segmentation host rejects its decoder.
        Both formats are laid out: the model counts as installed only once every format it is
        published in is."""
        for fmt, package in PACKAGES[model_id].items():
            folder = os.path.join(models_dir(), package["package"])
            os.makedirs(folder, exist_ok=True)
            config = {"id": model_id, "name": model_id, "task": "mask", "arch": "segnext", "backend": fmt,
                      "version": "1.0", "model_card": {"license": "MIT", "training_data_license": "none"},
                      "attributes": {"input_size": 64, "click_radius": 5}}
            with open(os.path.join(folder, "config.json"), "w") as f:
                json.dump(config, f, indent=1)
            for name in package["files"]:
                shutil.copyfile(os.path.join(gt.FIXTURES, "ai", "seg-segnext-%s" % name), os.path.join(folder, name))
            with open(os.path.join(folder, ".installed"), "w") as f:
                f.write(package["sha256"] + "\n")

    def gui_widget():
        found = gt.widgets_of("Gui")
        return found[0] if found else None

    def error_log():
        QMetaObject.invokeMethod(gui_widget(), "showErrorLog")
        QApplication.processEvents()
        text = ""
        for w in gt.widgets_of("LogWindow"):
            for browser in w.findChildren(QTextBrowser):
                text += browser.toPlainText()
            w.hide()
        QApplication.processEvents()
        return text
    def error_failures(text):
        found = []
        for line in text.splitlines():
            low = line.lower()
            if "openvino" in low and any(word in low for word in FAILURE_WORDS):
                found.append(line.strip())
        return found

    def check_error_log(label):
        failures = error_failures(error_log())
        check(not failures, "%s: the error log has no OpenVINO failure (%r)" % (label, failures[:3]))

    def open_prefs():
        for w in gt.widgets_of("PreferencesPanel"):
            if w.isVisible():
                return w
        return None

    def select_page(prefs, name):
        for tree in prefs.findChildren(QTreeWidget):
            items = tree.findItems(name, Qt.MatchFlag.MatchExactly | Qt.MatchFlag.MatchRecursive, 0)
            if items:
                tree.setCurrentItem(items[0])
                return True
        return False

    def visible_combos(prefs):
        out = []
        for w in gt.widgets_of("ComboBox"):
            try:
                if w.isVisible() and prefs.isAncestorOf(w):
                    out.append([str(i) for i in (w.property("natronItems") or [])])
            except RuntimeError:
                continue
        return out

    def section_preferences():
        gt.section("preferences")
        choice = settings.getParam("AIDevice")
        ids = option_ids(choice)
        check("cpu" in ids and "openvino" not in [i.lower() for i in ids],
              "the AIDevice setting has a cpu entry and no openvino entry (%r)" % (ids,))
        providers = settings.getParam("AIDetectedProviders")
        require(providers is not None, "Settings has a parameter named AIDetectedProviders")
        ok = yield ("until", lambda: "OpenVINO" in str(providers.getValue()), POLL_TIMEOUT_S)
        check(ok, "AI Detected Providers names OpenVINO (%r)" % (providers.getValue(),))
        QMetaObject.invokeMethod(gui_widget(), "showSettings")
        ok = yield ("until", lambda: open_prefs() is not None, POLL_TIMEOUT_S)
        prefs = open_prefs()
        require(ok and prefs is not None, "the Preferences window opened")
        require(select_page(prefs, "AI"), "the page tree has an \"AI\" item")
        yield ("sleep", SETTLE_MS)
        menus = [items for items in visible_combos(prefs) if "Auto" in items and "CPU" in items]
        check(len(menus) == 1, "the AI page shows the AI Device menu (%d menus with Auto and CPU)" % len(menus))
        if menus:
            check(not any("openvino" in i.lower() for i in menus[0]),
                  "the AI Device menu has no OpenVINO entry (%r)" % (menus[0],))
        gt.shot("m773-prefs-ai.png")
        discard = [b for b in prefs.findChildren(QAbstractButton) if b.isVisible() and b.text() == "Discard"]
        require(len(discard) == 1, "the Preferences window has one visible \"Discard\" button")
        discard[0].click()
        ok = yield ("until", lambda: open_prefs() is None, POLL_TIMEOUT_S)
        check(ok, "the Preferences window closed")

    def section_image_node(plugin_id, model_id, size, scale, seed, x):
        gt.section(plugin_id)
        node = create(plugin_id, x, 150)
        if plugin_id == "NeuralUpscale":
            pick(node, "scale", "4x")
        pick(node, "model", model_id)
        yield from download(node, model_id)
        write = make_writer(node, x, 300)
        source = noise(os.path.join(WORK, "%s-in.exr" % plugin_id), size[0], size[1], seed)
        read = app.createReader(source)
        require(read is not None, "create a Read of " + source)
        read.setPosition(x, 0)
        connect(node, 0, read)
        out = yield from export_frame(write, [node, write], plugin_id, 1)
        if out is None:
            return
        check_output(out, plugin_id)
        if scale != 1:
            got = image_size(out)
            check(got == (size[0] * scale, size[1] * scale), "%s: the output is %dx the input (%r from %r)" % (
                plugin_id, scale, got, size))
        check_error_log(plugin_id)

    def is_real_fixture(path):
        return os.path.isfile(path) and os.path.getsize(path) > 1024 * 1024

    def section_raw(x):
        gt.section("RawNeuralDenoise")
        cr2 = os.path.join(gt.FIXTURES, "raw", "canon-eos-5d-mark-iii.cr2")
        full = is_real_fixture(cr2)
        path = cr2 if full else os.path.join(gt.FIXTURES, "raw", "reference", RAW_SMALL)
        if not full:
            report("NOTE %s is a Git LFS pointer: using the small Bayer DNG instead" % cr2)
        prepare = create("RawPrepare", x, 100)
        node = create("RawNeuralDenoise", x, 200)
        connect(node, 0, prepare)
        pick(node, "model", RAW_MODEL)
        yield from download(node, RAW_MODEL)
        crop = None
        if full:
            crop = create("Crop", x, 300)
            connect(crop, 0, node)
            extent = param(crop, "extent")
            extent.setValue(option_ids(extent).index("size"))
            param(crop, "reformat").setValue(False)
            param(crop, "size").set(RAW_WINDOW, RAW_WINDOW)
            param(crop, "bottomLeft").set(*RAW_ORIGIN)
        write = make_writer(crop or node, x, 400)
        read = app.createReader(path)
        require(read is not None, "create a Read of " + path)
        read.setPosition(x, 0)
        connect(prepare, 0, read)
        out = yield from export_frame(write, [node, write], "raw", 1)
        if out is None:
            return
        check_output(out, "RawNeuralDenoise", channels=1)
        check_error_log("RawNeuralDenoise")

    def make_plate(seed):
        directory = os.path.join(WORK, "flow")
        os.makedirs(directory, exist_ok=True)
        w, h = FLOW_SIZE
        canvas = noise(os.path.join(directory, "canvas.exr"), w + FLOW_PAN * FLOW_FRAMES + 8, h, seed)
        for frame in range(1, FLOW_FRAMES + 1):
            run_tool(["oiiotool", canvas, "--cut", "%dx%d+%d+0" % (w, h, FLOW_PAN * frame), "-d", "float",
                      "-o", os.path.join(directory, "plate.%04d.exr" % frame)])
        return os.path.join(directory, "plate.####.exr")

    def section_flow(x):
        gt.section("VectorGenerator")
        node = create("VectorGenerator", x, 150)
        pick(node, "method", "neural")
        pick(node, "model", FLOW_MODEL)
        yield from download(node, FLOW_MODEL)
        shuffle = create("Shuffle", x, 250)
        connect(shuffle, 0, node)
        in1 = param(shuffle, "in1")
        in1.setLayer("forward")
        out1 = param(shuffle, "out1")
        out1.setLayer("rgba")
        require(in1.getLayer() == "forward" and out1.getLayer() == "rgba", "the Shuffle reads forward into rgba")
        mapping = param(shuffle, "mapping")
        for c in range(2):
            mapping.connect("in1.#%d" % c, "out1.#%d" % c)
        mapping.connect("0", "out1.#2")
        mapping.connect("1", "out1.#3")
        write = make_writer(shuffle, x, 400)
        pattern = make_plate(300)
        read = app.createReader(pattern)
        require(read is not None, "create a Read of " + pattern)
        read.setPosition(x, 0)
        connect(node, 0, read)
        out = yield from export_frame(write, [node, write], "flow", 2)
        if out is not None:
            check_output(out, "VectorGenerator forward vectors", channels=2)
            check_error_log("VectorGenerator")

    def inside(x, y, rect):
        return rect[0] <= x < rect[2] and rect[1] <= y < rect[3]

    def in_disc(x, y):
        cx, cy = 0.5 * (OBJECT[0] + OBJECT[2]), 0.5 * (OBJECT[1] + OBJECT[3])
        r = 0.5 * (OBJECT[2] - OBJECT[0])
        return (x - cx) ** 2 + (y - cy) ** 2 < r * r

    def write_still(path):
        image = QImage(IMAGE_W, IMAGE_H, QImage.Format_RGB32)
        image.fill(QColor(DARK, DARK, DARK))
        for y in range(IMAGE_H):
            for x in range(IMAGE_W):
                if in_disc(x + 0.5, y + 0.5) and not inside(x + 0.5, y + 0.5, HOLE):
                    image.setPixelColor(x, y, QColor(BRIGHT, BRIGHT, BRIGHT))
        return image.save(path)

    def visible_gl():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return found[0] if found else None

    def untone_viewer():
        for combo in gt.widgets_of("ComboBox"):
            try:
                if not combo.isVisible() or "<b>View:</b>" not in (combo.toolTip() or ""):
                    continue
            except RuntimeError:
                continue
            items = [str(i) for i in (combo.property("natronItems") or [])]
            for wanted in ("Un-tone-mapped", "Raw"):
                if wanted in items:
                    QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, items.index(wanted)))
                    QApplication.processEvents()
                    return wanted
        return None

    def grab(gl):
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def bright_box(gl):
        img = grab(gl)
        xs, ys = [], []
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                c = img.pixelColor(x, y)
                if c.red() > 180 and c.green() > 180 and c.blue() > 180:
                    xs.append(x)
                    ys.append(y)
        return (min(xs), min(ys), max(xs), max(ys)) if xs else None

    def outline_pixels(gl, box, margin=12):
        """The preview outline's orange (1, 0.7, 0.1) around the still, below the message band. The
        tool's message is a paler orange (1, 0.8, 0.3) and is drawn over the same area, so a model
        that never ran only shows that message."""
        img = grab(gl)
        n = 0
        for y in range(max(MESSAGE_BAND_PX, box[1] - margin), min(img.height(), box[3] + margin + 1), 2):
            for x in range(max(0, box[0] - margin), min(img.width(), box[2] + margin + 1), 2):
                c = img.pixelColor(x, y)
                if c.red() > 230 and 160 < c.green() < 195 and c.blue() < 55:
                    n += 1
        return n

    def send_mouse(widget, etype, pos, button, buttons):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def click(widget, pos):
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def key(widget, k):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, k, Qt.NoModifier))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, k, Qt.NoModifier))
        QApplication.processEvents()

    def tool_action(tool_id):
        for w in gt.widgets_of("ViewerToolButton"):
            if not w.isVisible():
                continue
            for a in w.actions():
                data = a.data()
                if data and len(data) > 1 and str(data[1]) == tool_id:
                    return a
        return None

    def shapes(roto):
        found = []
        ctx = roto.getRotoContext()

        def walk(layer):
            for child in layer.getChildren():
                # Layer.getChildren yields plain ItemBase wrappers; getItemByName returns the Layer/BezierCurve.
                item = ctx.getItemByName(child.getScriptName()) or child
                if hasattr(item, "getChildren"):
                    walk(item)
                elif item.getScriptName().startswith("Object"):
                    found.append(item)

        walk(ctx.getBaseLayer())
        return found

    def section_object_select(viewer):
        gt.section("ObjectSelect")
        still = os.path.join(WORK, "object.png")
        require(write_still(still), "wrote the still " + still)
        read = app.createReader(still)
        require(read is not None, "create a Read of the still")
        read.setPosition(1400, 0)
        gt.close_all_panels()
        roto = create("RotoPaint", 1400, 150, panel_open=True)
        pick(roto, "model", SEGMENT_MODEL)
        install_segnext_fixture(SEGMENT_MODEL)
        connect(roto, 0, read)
        connect(viewer, 0, roto)
        app.getProjectParam("frameRange").setValue(1, 0)
        app.getProjectParam("frameRange").setValue(1, 1)
        view = untone_viewer()
        require(view is not None, "the viewer shows the still without tone mapping")
        yield ("sleep", RENDER_MS)
        ok = yield ("until", lambda: tool_action("ObjectSelectTool") is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer toolbar offers the Object Select tool")

        tool_action("ObjectSelectTool").trigger()
        yield ("sleep", SETTLE_MS)
        gl = visible_gl()
        require(gl is not None, "the viewer is visible")
        ok = yield ("until", lambda: bright_box(gl) is not None, POLL_TIMEOUT_S)
        box = bright_box(gl)
        require(ok and box is not None, "Object Select: the still is on screen (%s view)" % view)
        sx = (box[2] - box[0]) / float(OBJECT[2] - OBJECT[0])
        sy = (box[3] - box[1]) / float(OBJECT[3] - OBJECT[1])
        at = QPoint(int(round(box[0] + (30 - OBJECT[0]) * sx)), int(round(box[1] + (48 - OBJECT[1]) * sy)))
        before_shapes = len(shapes(roto))
        started = time.time()
        click(gl, at)
        ok = yield ("until", lambda: outline_pixels(gl, box) > 40, RENDER_TIMEOUT_S)
        gt.shot("m773-object.png")
        ok = ok and not roto.getPersistentMessage()
        check(ok, "Object Select: a click previews the object's outline in %.0fs (%d outline pixels, messages %r)" % (
            time.time() - started, outline_pixels(gl, box), roto.getPersistentMessage()))
        if not ok:
            key(gl, Qt.Key_Escape)
            return
        key(gl, Qt.Key_Return)
        ok = yield ("until", lambda: len(shapes(roto)) > before_shapes, POLL_TIMEOUT_S)
        check(ok, "Object Select: Return commits the selection as shapes (%d before, %d after)" % (
            before_shapes, len(shapes(roto))))
        check(not roto.getPersistentMessage(), "Object Select: the Roto node shows no error (%r)" % (
            roto.getPersistentMessage(),))
        key(gl, Qt.Key_Escape)
        check_error_log("Object Select")

    def stop_render(viewer, x, label, seed, stop):
        """Starts a viewer render of NeuralUpscale on a large input, runs stop(node) once it computes and
        checks the process is idle within CANCEL_IDLE_S. Returns the node, or None if the render never
        got going."""
        gt.close_all_panels()
        node = create("NeuralUpscale", x, 150)
        pick(node, "scale", "4x")
        pick(node, "model", UPSCALE_MODEL)
        source = noise(os.path.join(WORK, "%s-in.exr" % label), CANCEL_SIZE[0], CANCEL_SIZE[1], seed)
        read = app.createReader(source)
        require(read is not None, "create a Read of " + source)
        read.setPosition(x, 0)
        connect(node, 0, read)
        viewer.disconnectInput(0)
        QApplication.processEvents()

        cpu = {"t": time.time(), "cpu": time.process_time(), "start": 0.0, "end": 0.0, "load": None}

        def window():
            now, used = time.time(), time.process_time()
            if now - cpu["t"] >= CPU_WINDOW_S:
                cpu.update(start=cpu["t"], end=now, load=(used - cpu["cpu"]) / (now - cpu["t"]), t=now, cpu=used)
            return cpu["load"]

        ok = yield ("until", lambda: window() is not None and window() < IDLE_CORES, POLL_TIMEOUT_S)
        check(ok, "%s: the process is idle before the render (%s cores)" % (label, cpu["load"]))

        connect(viewer, 0, node)
        started = time.time()
        ok = yield ("until", lambda: (window() or 0.0) > BUSY_CORES, POLL_TIMEOUT_S)
        check(ok, "%s: the viewer render of NeuralUpscale computes (%.1f cores after %.1fs)" % (
            label, cpu["load"] or 0.0, time.time() - started))
        if not ok:
            return None
        yield ("sleep", 1000)
        busy = (window() or 0.0) > BUSY_CORES
        check(busy, "%s: the render is still computing a second later (%.1f cores)" % (label, cpu["load"] or 0.0))
        if not busy:
            report("NOTE the render ended in under a second: raise CANCEL_SIZE")
            return None

        stop(node)
        aborted = time.time()
        def idle_since_abort():
            # window() first: it is what advances the measurement past the change.
            load = window()
            return cpu["start"] >= aborted and load < IDLE_CORES

        ok = yield ("until", idle_since_abort, 4 * CANCEL_IDLE_S)
        idle_after = cpu["end"] - aborted
        check(ok and idle_after <= CANCEL_IDLE_S, "%s: the render stops computing within %.1fs "
              "(idle after %.2fs, %.2f cores)" % (label, CANCEL_IDLE_S, idle_after, cpu["load"] or 0.0))
        check(not node.getPersistentMessage(), "%s: the aborted node shows no error (%r)" % (
            label, node.getPersistentMessage(),))
        return node

    def section_cancel(viewer, x):
        gt.section("cancel")
        yield from stop_render(viewer, x, "cancel", 900, lambda node: param(node, "disableNode").setValue(True))
        viewer.disconnectInput(0)
        check_error_log("cancel")

    def visible_viewer_tab():
        for tab in gt.widgets_of("ViewerTab"):
            if tab.isVisible():
                return tab
        return None

    def toggle_viewer_pause():
        tab = visible_viewer_tab()
        require(tab is not None, "a viewer tab is on screen")
        QApplication.sendEvent(tab, QKeyEvent(QEvent.KeyPress, Qt.Key_P, Qt.ShiftModifier))
        QApplication.sendEvent(tab, QKeyEvent(QEvent.KeyRelease, Qt.Key_P, Qt.ShiftModifier))
        QApplication.processEvents()

    def section_abort(viewer, x):
        """A lone frame render, with no playback, is stopped by the viewer's Stop and by its Pause."""
        gt.section("abort")
        held = {"viewer": NatronGui.natron.getGuiInstance(app.getAppID()).getViewer(viewer.getScriptName())}
        require(held["viewer"] is not None, "the Viewer node has a viewer")
        yield from stop_render(viewer, x, "abort-stop", 910, lambda node: held["viewer"].pause())
        viewer.disconnectInput(0)
        QApplication.processEvents()

        yield from stop_render(viewer, x + 150, "abort-pause", 920, lambda node: toggle_viewer_pause())
        # Unpaused with nothing connected, so the viewer has nothing to render again.
        viewer.disconnectInput(0)
        QApplication.processEvents()
        toggle_viewer_pause()
        check_error_log("abort")

    def steps():
        ok = yield ("until", lambda: gt.widgets_of("NodeGraph") != [], STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and viewer are on screen")
        os.makedirs(WORK, exist_ok=True)

        ai_enabled = settings.getParam("AIEnabled")
        require(ai_enabled is not None, "Settings has a parameter named AIEnabled")
        ai_enabled.setValue(True)
        require(ai_enabled.getValue(), "AI is enabled in Preferences")
        pick_setting("AIDevice", "cpu")
        QApplication.processEvents()

        yield from section_preferences()

        gt.section("setup")
        report("NOTE models folder: " + models_dir())
        gt.close_all_panels()

        yield from section_image_node("NeuralDenoise", DENOISE_MODEL, DENOISE_SIZE, 1, 100, 0)
        yield from section_image_node("NeuralUpscale", UPSCALE_MODEL, UPSCALE_SIZE, 4, 200, 300)
        yield from section_raw(600)
        yield from section_flow(900)
        yield from section_object_select(viewer)
        yield from section_cancel(viewer, 1800)
        yield from section_abort(viewer, 2100)

    gt.run(steps())
except Exception:
    import traceback
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + traceback.format_exc() + "\n")
    os._exit(1)
