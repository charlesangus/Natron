"""USDBakeTextures bakes a scene's bound look into UDIM files on the render thread, with the GUI kept
responsive, and stops promptly when the render is cancelled.

Graph: USDCard1 into USDAssignMaterial1's Scene input and a USDPreviewSurface1 into its Material input
(every prim, /*), and USDAssignMaterial1 into USDBakeTextures1. The surface has a constant Diffuse
Color, Roughness and Metallic.

Sections:
  - node: USDBakeTextures1's icon is in the bundled resources and its settings panel opens, listing
    its controls; the screenshot shows the node with its icon in the node graph and its panel;
  - bake: Diffuse Color, Roughness, Metallic and Ambient Occlusion (Occlusion Samples 64) at
    Resolution 2048, frame 1, rendered with app.render while a 50 ms Qt timer on the main thread
    records the wall-clock gap between its ticks. Each channel's tile 1001 file for frame 1 must exist
    and be non-empty, the node must report no error, and no gap may exceed MAX_GAP_MS;
  - abort: the same channels over frames 1 to ABORT_FRAMES into another folder. Once frame 1's files
    are written, the Rendering dialog's Cancel button is clicked: the dialog must close within
    ABORT_LIMIT_S, frame 1's files stay, not every frame is written, the node reports no error, and
    no heartbeat gap exceeds MAX_GAP_MS.

Screenshots: m313_bake_textures_node.png (node graph and panel), m313_bake_textures_rendering.png
(during the bake; its own cost is left out of the heartbeat) and m313_bake_textures_done.png, in
$NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m313_usd_bake_textures.py (1920x1080).
Exit status 0 only if every check passed.
"""
import glob
import os
import shutil
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
BAKE_TIMEOUT_S = float(os.environ.get("NATRON_TEST_BAKE_TIMEOUT_S", "600"))
SETTLE_MS = 700
HEARTBEAT_MS = 50
MAX_GAP_MS = 200.0
ABORT_LIMIT_S = 1.0
# Long enough that the render is still baking when Cancel is clicked after frame 1.
ABORT_FRAMES = 30
# Lets the render get into frame 2 before Cancel is clicked.
ABORT_AFTER_MS = 300
RESOLUTION = 2048
OCCLUSION_SAMPLES = 64
CHANNELS = ("diffuseColor", "roughness", "metallic", "ambientOcclusion")
FRAME_RANGE_MANUAL = 1
ICON = ":/Resources/Images/NativeNodes/USDBakeTextures.png"
PANEL_LABELS = ("Filename", "Prim Pattern", "Bake Grouping", "UV Primvar", "Resolution", "Padding",
                "Diffuse Color", "Ambient Occlusion", "Occlusion Samples", "Occlusion Distance",
                "Occlusion Scope", "Normal", "Normal Space", "Frame Range")

try:
    from PySide6.QtCore import QMetaObject, QTimer
    from PySide6.QtGui import QPixmap
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QPushButton

    import guitest as gt
    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, widgets_of

    BASE = os.path.join(OUT, "m313")
    BAKE_DIR = os.path.join(BASE, "bake")
    ABORT_DIR = os.path.join(BASE, "abort")
    if os.path.isdir(BASE):
        shutil.rmtree(BASE)
    os.makedirs(BASE)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    card = make("USDCard", 0, 0)
    surface = make("USDPreviewSurface", 250, 0)
    assign = make("USDAssignMaterial", 0, 120)
    bake = make("USDBakeTextures", 0, 240)

    param(surface, "diffuseColor").set(0.8, 0.3, 0.1, 1.0)
    param(surface, "roughness").setValue(0.35)
    param(surface, "metallic").setValue(0.6)
    param(assign, "primPattern").setValue("/*")
    param(bake, "resolution").setValue(RESOLUTION)
    for name in ("diffuseColor", "roughness", "metallic", "ambientOcclusion"):
        param(bake, name).setValue(True)
    param(bake, "occlusionSamples").setValue(OCCLUSION_SAMPLES)

    def set_range(first, last, directory):
        param(bake, "frameRange").setValue(FRAME_RANGE_MANUAL)
        param(bake, "firstFrame").setValue(first)
        param(bake, "lastFrame").setValue(last)
        param(bake, "filename").setValue(os.path.join(directory, "<group>", "<channel>.<UDIM>.####.exr"))

    def channel_file(directory, channel, frame):
        """The tile 1001 file of channel at frame, whatever folder the card's group is named."""
        found = glob.glob(os.path.join(directory, "*", "%s.1001.%04d.exr" % (channel, frame)))
        return found[0] if len(found) == 1 else None

    def frame_written(directory, frame):
        paths = [channel_file(directory, c, frame) for c in CHANNELS]
        return all(p is not None and os.path.getsize(p) > 0 for p in paths)

    def frames_with_files(directory):
        return sorted(set(int(os.path.basename(p).split(".")[-2]) for p in glob.glob(os.path.join(directory, "*", "*.exr"))))

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return hold(panel)
            except RuntimeError:
                continue
        return None

    def render_dialog():
        """The visible Rendering dialog ForegroundTaskDialog shows for app.render, or None."""
        for w in QApplication.topLevelWidgets():
            try:
                if w.objectName() == "ForegroundTaskDialog" and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def cancel_button(dialog):
        for b in dialog.findChildren(QPushButton):
            try:
                if b.isEnabled() and b.text() == "Cancel":
                    return hold(b)
            except RuntimeError:
                continue
        return None

    beat = {"last": None, "max_ms": 0.0, "ticks": 0, "phase": "", "worst": ""}
    heartbeat = QTimer()
    heartbeat.setInterval(HEARTBEAT_MS)

    def tick():
        now = time.monotonic()
        if beat["last"] is not None:
            gap = (now - beat["last"]) * 1000.0
            if gap > beat["max_ms"]:
                beat["max_ms"] = gap
                beat["worst"] = "%.1f ms %s" % (gap, beat["phase"])
        beat["last"] = now
        beat["ticks"] += 1

    heartbeat.timeout.connect(tick)

    def start_heartbeat(phase):
        beat.update(last=None, max_ms=0.0, ticks=0, phase=phase, worst="")
        heartbeat.start()

    def stop_heartbeat(what):
        heartbeat.stop()
        report("NOTE %s: longest heartbeat gap %.1f ms over %d ticks (%s)" % (what, beat["max_ms"], beat["ticks"], beat["worst"]))
        check(beat["ticks"] > 1, "%s: the heartbeat ticked (%d ticks)" % (what, beat["ticks"]))
        check(beat["max_ms"] <= MAX_GAP_MS,
              "%s: the GUI thread never stalls for more than %g ms (%.1f ms)" % (what, MAX_GAP_MS, beat["max_ms"]))

    def unmeasured_shot(name):
        """A screenshot is the script's own work on the GUI thread, so the gap across it is not counted."""
        shot(name)
        beat["last"] = None

    def steps():
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        require(assign.connectInput(0, card), "connect USDCard1 to USDAssignMaterial1's Scene input")
        require(assign.connectInput(1, surface), "connect USDPreviewSurface1 to USDAssignMaterial1's Material input")
        require(bake.connectInput(0, assign), "connect USDAssignMaterial1 to USDBakeTextures1")

        gt.section("node")
        check(not QPixmap(ICON).isNull(), "the USDBakeTextures icon is bundled (%s)" % ICON)
        graph = node_graph_view()
        app.selectNode(bake, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(bake) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDBakeTextures1's settings panel")
        QMetaObject.invokeMethod(node_graph_view(), "centerOnAllNodes")
        yield ("sleep", SETTLE_MS)
        texts = [w.text() for w in panel_of(bake).findChildren(QLabel)]
        for label in PANEL_LABELS:
            check(any(t.strip().rstrip(":") == label for t in texts), "the panel lists %s" % label)
        shot("m313_bake_textures_node.png")

        gt.section("bake")
        set_range(1, 1, BAKE_DIR)
        start_heartbeat("while baking")
        started = time.monotonic()
        app.render(bake, 1, 1)
        ok = yield ("until", lambda: render_dialog() is not None or frame_written(BAKE_DIR, 1), POLL_TIMEOUT_S)
        check(ok, "the bake starts")
        if render_dialog() is not None:
            unmeasured_shot("m313_bake_textures_rendering.png")
        ok = yield ("until", lambda: render_dialog() is None, BAKE_TIMEOUT_S)
        report("NOTE the bake took %.1f s" % (time.monotonic() - started))
        check(ok, "the bake finishes within %g s" % BAKE_TIMEOUT_S)
        stop_heartbeat("bake")
        for channel in CHANNELS:
            path = channel_file(BAKE_DIR, channel, 1)
            check(path is not None and os.path.getsize(path) > 0,
                  "%s is baked to a tile 1001 file for frame 1 (%r)" % (channel, path))
        check(not (bake.getPersistentMessage() or ""), "USDBakeTextures1 reports no error or warning (%r)" % bake.getPersistentMessage())
        shot("m313_bake_textures_done.png")

        gt.section("abort")
        set_range(1, ABORT_FRAMES, ABORT_DIR)
        start_heartbeat("while baking the range")
        app.render(bake, 1, ABORT_FRAMES)
        ok = yield ("until", lambda: frame_written(ABORT_DIR, 1), BAKE_TIMEOUT_S)
        require(ok, "frame 1 of the range is baked")
        yield ("sleep", ABORT_AFTER_MS)
        dialog = render_dialog()
        require(dialog is not None, "the Rendering dialog is still up after frame 1")
        button = cancel_button(dialog)
        require(button is not None, "the Rendering dialog has an enabled Cancel button")
        beat["phase"] = "while cancelling"
        started = time.monotonic()
        button.click()
        ok = yield ("until", lambda: render_dialog() is None, POLL_TIMEOUT_S)
        took = time.monotonic() - started
        check(ok and took <= ABORT_LIMIT_S,
              "the abort returns within %g s (%.2f s, dialog closed: %s)" % (ABORT_LIMIT_S, took, ok))
        beat["phase"] = "after the cancel"
        yield ("sleep", SETTLE_MS)
        stop_heartbeat("abort")
        frames = frames_with_files(ABORT_DIR)
        report("NOTE frames with files after the abort: %r" % (frames,))
        check(frame_written(ABORT_DIR, 1), "frame 1's files stay after the abort")
        check(len(frames) < ABORT_FRAMES, "the abort stops the bake before frame %d (%d frames)" % (ABORT_FRAMES, len(frames)))
        check(not (bake.getPersistentMessage() or ""), "the abort leaves no error or warning on USDBakeTextures1 (%r)" % bake.getPersistentMessage())

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
