"""The AI nodes on ncnn, with AI Device set to CPU and then to Vulkan.

Preferences: the AI Device menu lists Vulkan. The GPU device menu, whose order AI GPU Index counts,
is reported so a hidden software device (lavapipe) shows in the results.

Each node downloads its model through the node's Download Model button (the real downloader, from
the manifest's URLs), then renders a small input once per device through a float Write. The output
must be finite, not all zero and not flat. Each pass reads a different input, so the second pass
cannot be answered from the first one's cache.

Which device ran a model is not visible from Python, so a Vulkan pass of an ncnn model checks the
error log instead: no "No Vulkan device matches", no "<model> runs on the CPU instead of with
Vulkan" and no new "retrying on the CPU". Object Select's segmentation model ships both formats: under
AI Device = CPU both halves run its ONNX graphs on OpenVINO, under Vulkan its ncnn encoder runs on
Vulkan beside its ncnn decoder on the CPU. VectorGenerator's flow model is ONNX-only: under AI
Device = Vulkan it runs on OpenVINO on the CPU, so its Vulkan pass only shows the node still works
with that setting, and a NOTE says so.

Models land under $M772_AI_DATA_HOME (default $NATRON_GUI_TEST_OUT/m772-ai/data), so a rerun with the
same folder skips the downloads (about 730 MB in all, 422 MB of it SegNext).

Usage, in the natron-dev container, with lavapipe as the Vulkan device:
    VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json GUI_TEST_TIMEOUT=5400 \\
        Tests/gui/run-gui-test.sh Tests/gui/m772_ncnn_nodes.py <Natron.AppImage>
"""
import json
import os
import re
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

DEVICES = ("cpu", "vulkan")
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
# Far enough apart that no tile of one pass's window is in the other's.
RAW_ORIGINS = {"cpu": (1536, 1280), "vulkan": (3072, 1280)}
RAW_SMALL = {"cpu": "hotpixels-bayer.dng", "vulkan": "gainmap-bayer.dng"}

NO_DEVICE_TEXT = "No Vulkan device matches AI Device"
GPU_FALLBACK_TEXT = "runs on the CPU instead of with Vulkan"
TILE_RETRY_TEXT = "retrying on the CPU"

IMAGE_W, IMAGE_H = 128, 96
OBJECT = (24, 8, 104, 88)
HOLE = (52, 36, 76, 60)
# The tool's message is drawn 40 px below the viewport's top; its glyphs stay above this row.
MESSAGE_BAND_PX = 52
BRIGHT, DARK = 235, 20

try:
    import guitest as gt

    WORK = os.path.join(gt.OUT, "m772-ai")
    DATA_HOME = os.environ.get("M772_AI_DATA_HOME") or os.path.join(WORK, "data")
    os.makedirs(DATA_HOME, exist_ok=True)
    # The model registry reads the data location when it is first built, after this script starts.
    os.environ["XDG_DATA_HOME"] = DATA_HOME
    os.environ.pop("NATRON_AI_DEVICE", None)

    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, QStandardPaths, Qt, QTimer
    from PySide6.QtGui import QColor, QGuiApplication, QImage, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QAbstractButton, QApplication, QMessageBox, QTextBrowser, QTreeWidget

    import NatronEngine
    from guitest import check, report, require

    with open(os.path.join(gt.ROOT, "Engine", "Ai", "data", "ai_models.json")) as f:
        # Each model's fields are those of the package it runs from: ncnn when it has one.
        MANIFEST = {e["id"]: dict(e, **e["packages"].get("ncnn", e["packages"]["onnx"]))
                    for e in json.load(f)["models"]}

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

    def set_device(device):
        pick_setting("aiDevice", device)
        settings.getParam("aiGpuIndex").setValue(0)
        QApplication.processEvents()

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

    def installed(model_id):
        return all(os.path.isfile(os.path.join(models_dir(), package["package"], name))
                   for package in MANIFEST[model_id]["packages"].values() for name in package["files"])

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

    def check_no_fallback(model_id, before, label):
        """For a Vulkan pass of an ncnn model: the log shows no sign that it ran on the CPU."""
        after = error_log()
        package = MANIFEST[model_id]["package"]
        no_device = NO_DEVICE_TEXT in after
        gpu_failed = [line for line in after.splitlines() if GPU_FALLBACK_TEXT in line and package in line]
        retries = after.count(TILE_RETRY_TEXT) - before.count(TILE_RETRY_TEXT)
        check(not no_device, "%s: AI Device Vulkan with AI GPU Index 0 finds a Vulkan device (no %r in the error log)" % (
            label, NO_DEVICE_TEXT))
        check(not gpu_failed, "%s: %s did not fall back from Vulkan to the CPU (%r)" % (label, package, gpu_failed[:1]))
        check(retries == 0, "%s: no tile was retried on the CPU (%d new %r)" % (label, retries, TILE_RETRY_TEXT))

    def ncnn_log_notes():
        path = os.path.join(gt.OUT, "natron.log")
        try:
            with open(path, errors="replace") as f:
                lines = [line.strip() for line in f if re.match(r"\s*\[\d+ .*\]\s+queue", line)]
        except OSError:
            lines = []
        for line in lines[:8]:
            report("NOTE ncnn Vulkan device: " + line)
        if not lines:
            report("NOTE natron.log has no ncnn Vulkan device lines yet (ncnn prints them when it first starts Vulkan)")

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
        ids = option_ids(settings.getParam("aiDevice"))
        check("vulkan" in ids and "cpu" in ids, "the aiDevice setting has cpu and vulkan entries (%r)" % (ids,))
        QMetaObject.invokeMethod(gui_widget(), "showSettings")
        ok = yield ("until", lambda: open_prefs() is not None, POLL_TIMEOUT_S)
        prefs = open_prefs()
        require(ok and prefs is not None, "the Preferences window opened")

        require(select_page(prefs, "GPU"), "the page tree has a \"GPU\" item")
        yield ("sleep", SETTLE_MS)
        gpu_menus = [items for items in visible_combos(prefs) if items and items[0] == "Automatic"]
        if gpu_menus:
            devices = gpu_menus[0][1:]
            report("NOTE GPU device menu (AI GPU Index counts these from 0): %r" % (devices,))
            software = [d for d in devices if "(CPU)" in d]
            if not devices:
                report("NOTE the GPU device menu lists no Vulkan device: AI Device Vulkan has nothing to run on")
            elif not software:
                report("NOTE no software Vulkan device (lavapipe) is in the GPU device menu")
        else:
            report("NOTE the GPU page shows no GPU device menu")

        require(select_page(prefs, "AI"), "the page tree has an \"AI\" item")
        yield ("sleep", SETTLE_MS)
        menus = [items for items in visible_combos(prefs) if "Auto" in items and "CPU" in items]
        check(len(menus) == 1, "the AI page shows the AI Device menu (%d menus with Auto and CPU)" % len(menus))
        if menus:
            check("Vulkan" in menus[0], "the AI Device menu lists Vulkan (%r)" % (menus[0],))
        gt.shot("m772-prefs-ai.png")
        providers = settings.getParam("aiDetectedProviders")
        if providers is not None:
            report("NOTE AI Detected Providers: %r" % (
                providers.getValue(),))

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
        report("NOTE %s runs %s (%s): %s" % (plugin_id, model_id, "ncnn" if model_id_is_ncnn(model_id) else "ONNX",
                                             MANIFEST[model_id]["files"][0]))
        write = make_writer(node, x, 300)
        for n, device in enumerate(DEVICES):
            label = "%s %s" % (plugin_id, device)
            set_device(device)
            source = noise(os.path.join(WORK, "%s-%s-in.exr" % (plugin_id, device)), size[0], size[1], seed + n)
            read = app.createReader(source)
            require(read is not None, "create a Read of " + source)
            read.setPosition(x, 0)
            connect(node, 0, read)
            before = error_log()
            out = yield from export_frame(write, [node, write], "%s-%s" % (plugin_id, device), 1)
            if out is None:
                continue
            check_output(out, label)
            if scale != 1:
                got = image_size(out)
                check(got == (size[0] * scale, size[1] * scale), "%s: the output is %dx the input (%r from %r)" % (
                    label, scale, got, size))
            if device == "vulkan":
                check_no_fallback(model_id, before, label)

    def model_id_is_ncnn(model_id):
        return any(name.endswith(".ncnn.param") for name in MANIFEST[model_id]["files"])

    def is_real_fixture(path):
        return os.path.isfile(path) and os.path.getsize(path) > 1024 * 1024

    def section_raw(x):
        gt.section("RawNeuralDenoise")
        cr2 = os.path.join(gt.FIXTURES, "raw", "canon-eos-5d-mark-iii.cr2")
        full = is_real_fixture(cr2)
        if not full:
            report("NOTE %s is a Git LFS pointer: using the small Bayer DNGs instead" % cr2)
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
        write = make_writer(crop or node, x, 400)
        read = None
        for device in DEVICES:
            label = "RawNeuralDenoise %s" % device
            set_device(device)
            path = cr2 if full else os.path.join(gt.FIXTURES, "raw", "reference", RAW_SMALL[device])
            if read is None or not full:
                read = app.createReader(path)
                require(read is not None, "create a Read of " + path)
                read.setPosition(x, 0)
                connect(prepare, 0, read)
            if crop is not None:
                param(crop, "bottomLeft").set(*RAW_ORIGINS[device])
            before = error_log()
            out = yield from export_frame(write, [node, write], "raw-%s" % device, 1)
            if out is None:
                continue
            check_output(out, label, channels=1)
            if device == "vulkan":
                check_no_fallback(RAW_MODEL, before, label)

    def make_plate(device, seed):
        directory = os.path.join(WORK, "flow-" + device)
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
        report("NOTE %s is ONNX-only (%r): with AI Device Vulkan it runs on OpenVINO on the CPU, "
               "not on ncnn's Vulkan, so its Vulkan pass cannot show Vulkan use" % (FLOW_MODEL, MANIFEST[FLOW_MODEL]["files"]))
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
        for n, device in enumerate(DEVICES):
            set_device(device)
            pattern = make_plate(device, 300 + n)
            read = app.createReader(pattern)
            require(read is not None, "create a Read of " + pattern)
            read.setPosition(x, 0)
            connect(node, 0, read)
            out = yield from export_frame(write, [node, write], "flow-%s" % device, 2)
            if out is not None:
                check_output(out, "VectorGenerator %s forward vectors" % device, channels=2)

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
        yield from download(roto, SEGMENT_MODEL)
        report("NOTE %s runs %s (%s) under AI Device Vulkan, and its ONNX graphs on OpenVINO under CPU" % (
            SEGMENT_MODEL, "ncnn" if model_id_is_ncnn(SEGMENT_MODEL) else "ONNX", MANIFEST[SEGMENT_MODEL]["files"][0]))
        connect(roto, 0, read)
        connect(viewer, 0, roto)
        app.getProjectParam("frameRange").setValue(1, 0)
        app.getProjectParam("frameRange").setValue(1, 1)
        view = untone_viewer()
        require(view is not None, "the viewer shows the still without tone mapping")
        yield ("sleep", RENDER_MS)
        ok = yield ("until", lambda: tool_action("ObjectSelectTool") is not None, POLL_TIMEOUT_S)
        require(ok, "the viewer toolbar offers the Object Select tool")

        for device in DEVICES:
            label = "Object Select %s" % device
            set_device(device)
            before_log = error_log()
            # The segmenter keeps its session while the tool stays picked; leaving the tool drops it, so
            # the next pick encodes the Source with the new device setting.
            leave = tool_action("SelectAllTool")
            if leave is not None:
                leave.trigger()
                yield ("sleep", SETTLE_MS)
            tool_action("ObjectSelectTool").trigger()
            yield ("sleep", SETTLE_MS)
            gl = visible_gl()
            require(gl is not None, "the viewer is visible")
            ok = yield ("until", lambda: bright_box(gl) is not None, POLL_TIMEOUT_S)
            box = bright_box(gl)
            require(ok and box is not None, "%s: the still is on screen (%s view)" % (label, view))
            sx = (box[2] - box[0]) / float(OBJECT[2] - OBJECT[0])
            sy = (box[3] - box[1]) / float(OBJECT[3] - OBJECT[1])
            at = QPoint(int(round(box[0] + (30 - OBJECT[0]) * sx)), int(round(box[1] + (48 - OBJECT[1]) * sy)))
            before_shapes = len(shapes(roto))
            started = time.time()
            click(gl, at)
            ok = yield ("until", lambda: outline_pixels(gl, box) > 40, RENDER_TIMEOUT_S)
            gt.shot("m772-object-%s.png" % device)
            check(ok, "%s: a click previews the object's outline in %.0fs (%d outline pixels, messages %r)" % (
                label, time.time() - started, outline_pixels(gl, box), roto.getPersistentMessage()))
            if not ok:
                key(gl, Qt.Key_Escape)
                continue
            key(gl, Qt.Key_Return)
            ok = yield ("until", lambda: len(shapes(roto)) > before_shapes, POLL_TIMEOUT_S)
            check(ok, "%s: Return commits the selection as shapes (%d before, %d after)" % (
                label, before_shapes, len(shapes(roto))))
            check(not roto.getPersistentMessage(), "%s: the Roto node shows no error (%r)" % (
                label, roto.getPersistentMessage()))
            if device == "vulkan" and model_id_is_ncnn(SEGMENT_MODEL):
                check_no_fallback(SEGMENT_MODEL, before_log, label)

    def steps():
        ok = yield ("until", lambda: gt.widgets_of("NodeGraph") != [], STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the main window and viewer are on screen")
        os.makedirs(WORK, exist_ok=True)

        yield from section_preferences()

        gt.section("setup")
        ai_enabled = settings.getParam("aiEnabled")
        require(ai_enabled is not None, "Settings has a parameter named aiEnabled")
        ai_enabled.setValue(True)
        require(ai_enabled.getValue(), "AI is enabled in Preferences")
        report("NOTE models folder: " + models_dir())
        gt.close_all_panels()

        yield from section_image_node("NeuralDenoise", DENOISE_MODEL, DENOISE_SIZE, 1, 100, 0)
        yield from section_image_node("NeuralUpscale", UPSCALE_MODEL, UPSCALE_SIZE, 4, 200, 300)
        yield from section_raw(600)
        yield from section_flow(900)
        yield from section_object_select(viewer)
        ncnn_log_notes()

    gt.run(steps())
except Exception:
    import traceback
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + traceback.format_exc() + "\n")
    os._exit(1)
