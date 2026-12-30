import glob
import hashlib
import os
import struct
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 840
POLL_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 480.0
SETTLE_MS = 700
VIEWER_SETTLE_MS = 2500
LAST_FRAME = 48
STORM_FRAME = 24
CORRUPT_FRAME = 1
HEADER_HASH_BYTE = 16
GUIDE_FRAME = 4
HEARTBEAT_MS = 100
HEARTBEAT_MAX_GAP_S = 3.0
CANCELLED_VERSION = 2
CANCEL_TIMEOUT_S = 10.0
CANCEL_SETTLE_MS = 3000
VOXEL_SIZE = 0.2
USE_GPU_OFF = 2
MODE_SAVE = 0
REFLECTION_DISABLED = 0
MODE_LOAD = 1
FRAME_RANGE_MANUAL = 2
COMPRESSION_NONE = 0
EMISSION_BLACKBODY = 2
VISUALIZE_PLANE = 0
AXIS_Z = 2
EDITED_REFLECTION = 0.5
EDIT_LABEL = "Reflection Amount"
# The emitter is 1 across, so a guide slice through the smoke is far wider than this.
MIN_EXTENT = 0.3
FLAT = 1e-6
# In 0-255 levels summed over R, G and B.
MIN_EMISSION_GAIN = 3.0

RENDER_SIZE = (480, 270)
STORM_ID = "HdStormRendererPlugin"
STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 1
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 50
        float horizontalAperture = 20.955
        float verticalAperture = 11.787
        float2 clippingRange = (0.1, 200)
        double3 xformOp:translate = (0, 2, 20)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
"""

VDB_MAGIC = 0x56444220


# Grid metadata holds write-time values, so a grid is hashed from its transform on.
class VDBHasher(object):

    def __init__(self, data):
        self.data = data
        self.at = 0

    def take(self, n):
        if self.at + n > len(self.data):
            raise ValueError("the file ends inside a record at byte %d" % self.at)
        out = self.data[self.at:self.at + n]
        self.at += n
        return out

    def unpack(self, fmt):
        return struct.unpack("<" + fmt, self.take(struct.calcsize("<" + fmt)))

    def string(self):
        return self.take(self.unpack("I")[0]).decode("utf-8", "replace")

    def skip_meta(self):
        for _ in range(self.unpack("i")[0]):
            self.string()
            self.string()
            self.take(self.unpack("I")[0])

    def hashes(self):
        magic, _version = self.unpack("qI")
        if magic != VDB_MAGIC:
            raise ValueError("not an OpenVDB file")
        self.unpack("II")
        if not self.unpack("b")[0]:
            raise ValueError("a file without grid offsets")
        # The file's UUID differs on every write, so it is left out.
        self.take(36)
        self.skip_meta()
        found = {}
        for _ in range(self.unpack("i")[0]):
            name = self.string()
            kind = self.string()
            self.string()
            grid_at, _block_at, end_at = self.unpack("qqq")
            self.at = grid_at
            self.unpack("I")
            self.skip_meta()
            if end_at > len(self.data) or end_at < self.at:
                raise ValueError("grid %s ends at byte %d, outside the file" % (name, end_at))
            found[name.split("\x1e")[0]] = (kind, hashlib.sha1(self.data[self.at:end_at]).hexdigest())
            self.at = end_at
        return found


def vdb_hashes(path):
    with open(path, "rb") as f:
        return VDBHasher(f.read()).hashes()


try:
    import faulthandler

    import NatronGui
    from PySide6.QtCore import QMetaObject, Qt, QTimer
    from PySide6.QtGui import QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QCheckBox, QDialogButtonBox, QLabel, QLineEdit, QMainWindow, QWidget

    import guitest as gt
    import shader_graph_util as sg
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    folder = os.path.join(OUT, "m896-pyro-explosion")
    for sub in ("", "vdb", "geo", "corrupt"):
        path = os.path.join(folder, sub)
        if not os.path.isdir(path):
            os.makedirs(path)
    for sub in ("vdb", "geo", "corrupt"):
        for name in os.listdir(os.path.join(folder, sub)):
            os.remove(os.path.join(folder, sub, name))
    project_path = os.path.join(folder, "m896_pyro_explosion.ntp")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)
    run_started = time.monotonic()

    gui_app = NatronGui.natron.getGuiInstance(0)
    require(gui_app is not None, "natron.getGuiInstance(0) returns the main window's app")

    _held = []

    # A child wrapper dies with a temporary parent wrapper.
    def hold(w):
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
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    def node_names():
        return set(n.getScriptName() for n in app.getChildren())

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(-600, 0)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")


    # The builder is wrapped so that a toolset's traceback lands in this test's report.
    import pyroToolsets

    toolset_errors = []
    _build_plume = pyroToolsets.build_plume

    def _capturing_build(*args, **kwargs):
        try:
            return _build_plume(*args, **kwargs)
        except Exception:
            toolset_errors.append(traceback.format_exc())
            raise

    pyroToolsets.build_plume = _capturing_build

    def run_explosion():
        plugin_id = "PyroExplosionToolset"
        require(plugin_id in NatronGui.natron.getPluginIDs(), "the %s toolset is registered" % plugin_id,
                plugin_problem(plugin_id))
        gui_app.clearSelection()
        before = node_names()
        gui_app.createNodeInGraph(plugin_id)
        require(not toolset_errors, "the Explosion toolset builds without raising%s"
                % ((": " + toolset_errors[-1]) if toolset_errors else ""))
        gt.close_all_panels()
        gui_app.clearSelection()
        created = {}
        for name in sorted(node_names() - before):
            node = app.getNode(name)
            created.setdefault(node.getPluginID(), []).append(node)
        report("NOTE the Explosion created %r" % dict((k, [n.getScriptName() for n in v]) for k, v in created.items()))
        n = {}
        for plugin in ("PyroSolver", "VolumeRasterizeAttributes", "GeoFileCache", "PyroDisturb", "GeoToUSD",
                       "USDVolumeMaterial", "USDAssignMaterial"):
            nodes = created.get(plugin, [])
            require(len(nodes) == 1, "the Explosion creates one %s (got %d)" % (plugin, len(nodes)))
            n[plugin] = nodes[0]
        cache_input = n["GeoFileCache"].getInput(0)
        require(cache_input is not None and cache_input.getScriptName() == n["PyroSolver"].getScriptName(),
                "the Explosion's GeoFileCache reads its PyroSolver")
        return n


    def view():
        visible = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(visible[0]) if visible else None

    def prop(name):
        # The viewport can be rebuilt while the graph evaluates, so it is looked up on every read and
        # asked to publish its bounds each time, never once.
        try:
            v = view()
            if v is None:
                return None
            v.setProperty("natronGeoPublishBounds", True)
            return v.property(name)
        except RuntimeError:
            return None

    def refreshes():
        return int(prop("natronGeoRefreshes") or 0)

    def bounds():
        b = prop("natronGeoBounds")
        if not b or len(b) != 6:
            return None
        return [float(x) for x in b]

    def flat_slice(b):
        if b is None:
            return False
        e = [b[i + 3] - b[i] for i in range(3)]
        return e[2] < FLAT and e[0] > MIN_EXTENT and e[1] > MIN_EXTENT

    def geo_shown(frame):
        return prop("natronGeoFrame") == frame and not prop("natronSceneError")

    def view_on(node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to %s" % node.getScriptName())
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the 3D view is up")

    def show(frame, extra=None):
        py_viewer.seek(frame)
        ok = yield ("until", lambda: geo_shown(frame) and (extra is None or extra()), POLL_TIMEOUT_S)
        check(ok, "the 3D view shows frame %d (%r)" % (frame, prop("natronSceneError")))
        return ok

    def screenshot(name):
        yield ("sleep", SETTLE_MS)
        modal = QApplication.activeModalWidget()
        require(modal is None, "no modal dialog is open for %s (%r)" % (name, modal.windowTitle() if modal else None))
        shot(name)


    def add_probe(n):
        cache = n["GeoFileCache"]
        x, y = cache.getPosition()
        write = make("VDBWrite", x - 300, y)
        require(write.connectInput(0, cache), "connect the VDBWrite to the GeoFileCache")
        param(write, "compression").setValue(COMPRESSION_NONE)
        param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)
        n["write"] = write

    def grids_over(n, first, last, label, keep):
        write = n["write"]
        stem = "%s_f%d" % (label, first) if first == last else label
        paths = dict((f, os.path.join(folder, "vdb", "%s.%04d.vdb" % (stem, f))) for f in range(first, last + 1))
        param(write, "filename").setValue(os.path.join(folder, "vdb", stem + ".####.vdb"))
        param(write, "firstFrame").setValue(first)
        param(write, "lastFrame").setValue(last)
        started = time.monotonic()
        # Blocking, so the render has finished before the next knob change or render starts.
        app.renderBlocking(write, first, last)
        state = {"grids": {}, "error": None}

        def written():
            for frame, path in sorted(paths.items()):
                if frame in state["grids"]:
                    continue
                if not os.path.exists(path) or os.path.getsize(path) == 0:
                    return False
                # The poll swallows a predicate's exceptions, so a file the reader rejects is kept
                # here to be reported rather than lost to the timeout.
                try:
                    grids = vdb_hashes(path)
                except (ValueError, struct.error) as e:
                    state["error"] = "frame %d: %s: %s" % (frame, type(e).__name__, e)
                    return False
                if not grids:
                    return False
                state["grids"][frame] = grids
                if not keep:
                    os.remove(path)
            state["error"] = None
            return True

        ok = yield ("until", written, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, GeoFileCache message %r, solver message %r, reader error %r"
                   % (write.getPersistentMessage(), n["GeoFileCache"].getPersistentMessage(),
                      n["PyroSolver"].getPersistentMessage(), state["error"]))
        require(ok, "%s: the VDBWrite writes frames %d to %d, each holding grids (got %r)"
                % (label, first, last, sorted(state["grids"])))
        report("NOTE %s frames %d to %d written in %.1f s" % (label, first, last, time.monotonic() - started))
        return state["grids"]

    def grids_at(n, frame, label):
        grids = yield from grids_over(n, frame, frame, label, True)
        report("NOTE %s frame %d: %s" % (label, frame, ", ".join(
            "%s %s %s" % (g, v[0], v[1][:12]) for g, v in sorted(grids[frame].items()))))
        return grids[frame]

    def corrupt_cache(n):
        cache = n["GeoFileCache"]
        write = n["write"]
        name = "%s.v001.%04d.ngeo" % (cache.getScriptName(), CORRUPT_FRAME)
        with open(os.path.join(folder, "geo", name), "rb") as f:
            data = bytearray(f.read())
        require(len(data) > HEADER_HASH_BYTE, "the frame %d cache file holds a header" % CORRUPT_FRAME)
        # Inside the header's content hash, so the file parses whole and fails only the hash check.
        data[HEADER_HASH_BYTE] ^= 0x01
        with open(os.path.join(folder, "corrupt", name), "wb") as f:
            f.write(bytes(data))
        filename = param(cache, "filename")
        original = filename.getValue()
        filename.setValue(os.path.join(folder, "corrupt", "%s.v001.$F4.ngeo" % cache.getScriptName()))
        stem = "corrupt_f%d" % CORRUPT_FRAME
        path = os.path.join(folder, "vdb", "%s.%04d.vdb" % (stem, CORRUPT_FRAME))
        param(write, "filename").setValue(os.path.join(folder, "vdb", stem + ".####.vdb"))
        param(write, "firstFrame").setValue(CORRUPT_FRAME)
        param(write, "lastFrame").setValue(CORRUPT_FRAME)
        app.renderBlocking(write, CORRUPT_FRAME, CORRUPT_FRAME)

        def messages():
            return (cache.getPersistentMessage() or "", write.getPersistentMessage() or "")

        ok = yield ("until", lambda: all("corrupt" in m for m in messages()), POLL_TIMEOUT_S)
        check(ok, "the corrupt cache file's error is on the GeoFileCache and the VDBWrite (%r)" % (messages(),))
        check(not os.path.exists(path), "the VDBWrite writes nothing from the corrupt cache file")
        yield ("sleep", SETTLE_MS)
        check(all("corrupt" in m for m in messages()),
              "the error stays on both nodes once the render's queued work has run (%r)" % (messages(),))

        filename.setValue(original)
        grids = yield from grids_at(n, CORRUPT_FRAME, "restored")
        check(bool(grids), "the good cache file loads again at frame %d" % CORRUPT_FRAME)
        check(messages() == ("", ""), "a good load clears the error from both nodes (%r)" % (messages(),))


    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    # A knob's widget carries no object name; its tooltip starts with the knob's script name.
    def knob_widget(panel, script_name, widget_class):
        if panel is None:
            return None
        tag = "<b>%s</b>" % script_name
        for w in panel.findChildren(QWidget):
            try:
                if gt.class_name(w) == widget_class and w.isVisible() and tag in w.toolTip():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    # Only a running task's Pause button is enabled.
    def running_task():
        for panel in widgets_of("ProgressPanel"):
            hold(panel)
            for w in panel.findChildren(QWidget):
                try:
                    if (gt.class_name(w) in ("Button", "QPushButton") and w.isEnabled()
                            and "Pause the task" in w.toolTip()):
                        return True
                except RuntimeError:
                    continue
        return False

    # The dialog runs its own modal loop, so it is driven from a timer.
    def drive_render_dialog(seen):
        timer = QTimer()
        timer.setInterval(100)

        def poll():
            dialogs = [d for d in widgets_of("RenderDialog") if d.isVisible()]
            if not dialogs:
                return
            timer.stop()
            dialog = hold(dialogs[0])
            seen["dialog"] = True
            for box in dialog.findChildren(QCheckBox):
                if "background" in box.text().lower():
                    box.setChecked(True)
                    seen["background"] = True
            boxes = [b for b in dialog.findChildren(QDialogButtonBox) if b.isVisible()]
            if boxes and boxes[0].button(QDialogButtonBox.Ok) is not None:
                boxes[0].button(QDialogButtonBox.Ok).click()
            else:
                dialog.reject()

        timer.timeout.connect(poll)
        timer.start()
        hold(timer)
        return timer

    def cache_files(n, version=1):
        pattern = os.path.join(folder, "geo", "%s.v%03d.*.ngeo" % (n["GeoFileCache"].getScriptName(), version))
        found = []
        for path in glob.glob(pattern):
            try:
                found.append(int(path.rsplit(".", 2)[-2]))
            except ValueError:
                continue
        return sorted(found)

    def running_cancel_button():
        for panel in widgets_of("ProgressPanel"):
            hold(panel)
            for w in panel.findChildren(QWidget):
                try:
                    if not (gt.class_name(w) in ("Button", "QPushButton") and w.isEnabled()
                            and "Pause the task" in w.toolTip()):
                        continue
                    for sibling in w.parentWidget().findChildren(QWidget):
                        if gt.class_name(sibling) in ("Button", "QPushButton") and "Cancel and remove" in sibling.toolTip():
                            return hold(sibling)
                except RuntimeError:
                    continue
        return None

    def start_background_render(n, heartbeat):
        cache = n["GeoFileCache"]
        gt.close_all_panels()
        # Every finished render of an output node, the VDBWrite's included, makes the Progress panel the current
        # tab of the node graph's pane, so the graph is hidden until its tab is brought back.
        graph = hold(sg.show_root_graph(app))
        require(graph is not None, "the root node graph is shown")
        app.clearSelection()
        app.selectNode(cache, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(cache) is not None, POLL_TIMEOUT_S)
        require(ok, "open the GeoFileCache's settings panel")
        found = yield ("until", lambda: knob_widget(panel_of(cache), "render", "QPushButton") is not None, POLL_TIMEOUT_S)
        require(found, "found the GeoFileCache panel's Render button")
        seen = {}
        driver = drive_render_dialog(seen)
        if heartbeat is not None:
            heartbeat.start()
        knob_widget(panel_of(cache), "render", "QPushButton").click()
        driver.stop()
        require(seen.get("dialog", False), "the GeoFileCache's Render button opens the Render dialog")
        require(seen.get("background", False), "the Render dialog's background box is checked")
        check(QApplication.activeModalWidget() is None, "a background render leaves the interface usable")

    def render_cache_in_background(n):
        cache = n["GeoFileCache"]
        wanted = list(range(1, LAST_FRAME + 1))
        beats = []
        heartbeat = hold(QTimer())
        heartbeat.setInterval(HEARTBEAT_MS)
        heartbeat.timeout.connect(lambda: beats.append(time.monotonic()))
        started = time.monotonic()
        yield from start_background_render(n, heartbeat)
        at_return = cache_files(n)
        check(at_return != wanted, "the Render button returns while the background render is still writing (%d of %d "
              "frames already written)" % (len(at_return), LAST_FRAME))
        ok = yield ("until", lambda: cache_files(n) == wanted, RENDER_TIMEOUT_S)
        heartbeat.stop()
        if not ok:
            report("NOTE GeoFileCache message %r, the geo folder holds %r"
                   % (cache.getPersistentMessage(), sorted(os.listdir(os.path.join(folder, "geo")))))
        require(ok, "the background render writes frames 1 to %d of the cache (got %r)" % (LAST_FRAME, cache_files(n)))
        marks = beats + [time.monotonic()]
        gap = max([b - a for a, b in zip(marks, marks[1:])] or [float("inf")])
        check(gap < HEARTBEAT_MAX_GAP_S, "the interface handles events throughout the background render (%d timer "
              "ticks, the longest wait %.2f s)" % (len(beats), gap))
        done = yield ("until", lambda: not running_task(), POLL_TIMEOUT_S)
        check(done, "the Progress panel's render task finishes")
        report("NOTE the background render wrote %d frames in %.1f s" % (LAST_FRAME, time.monotonic() - started))
        gt.close_all_panels()

    def cancel_background_render(n):
        version = param(n["GeoFileCache"], "version")
        version.setValue(CANCELLED_VERSION)
        yield from start_background_render(n, None)
        ok = yield ("until", lambda: cache_files(n, CANCELLED_VERSION) and running_cancel_button() is not None,
                    RENDER_TIMEOUT_S)
        require(ok, "the second background render is running and writing frames")
        asked = time.monotonic()
        running_cancel_button().click()
        stopped = yield ("until", lambda: not running_task(), CANCEL_TIMEOUT_S)
        check(stopped, "the Progress panel's Cancel ends the background render within %g s (took %.1f s)"
              % (CANCEL_TIMEOUT_S, time.monotonic() - asked))
        written = cache_files(n, CANCELLED_VERSION)
        yield ("sleep", CANCEL_SETTLE_MS)
        later = cache_files(n, CANCELLED_VERSION)
        check(later == written and len(later) < LAST_FRAME, "the cancelled render writes no more frames (%d when "
              "cancelled, %d %d ms later)" % (len(written), len(later), CANCEL_SETTLE_MS))
        version.setValue(1)
        gt.close_all_panels()

    def options(p):
        return [str(o) for o in p.getOptions()]

    def choose(p, wanted):
        ids = [o.lower() for o in options(p)]
        if wanted.lower() in ids:
            p.set(ids.index(wanted.lower()))
            return True
        return False

    def storm_render(n):
        stage_path = os.path.join(folder, "camera.usda")
        with open(stage_path, "w") as f:
            f.write(STAGE)
        assign = n["USDAssignMaterial"]
        x, y = assign.getPosition()
        read = make("USDRead", x + 300, y)
        merge = make("USDMerge", x + 150, y + 80)
        settings = make("USDRenderSettings", x + 150, y + 160)
        render = make("USDRender", x + 150, y + 240)
        param(read, "filename").setValue(stage_path)
        require(merge.connectInput(0, read), "connect the USDMerge to the camera stage")
        require(merge.connectInput(1, assign), "connect the USDMerge to the Explosion's USDAssignMaterial")
        require(settings.connectInput(0, merge), "connect the USDRenderSettings to the USDMerge")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        work_path = os.path.join(folder, "storm_work.png")
        writer = app.createWriter(work_path)
        require(writer is not None, "create a Write")
        writer.setPosition(x + 150, y + 320)
        require(writer.connectInput(0, render), "connect the Write to the USDRender")

        app.addFormat("m896storm %dx%d" % RENDER_SIZE)
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            index = next((i for i, o in enumerate(options(fmt)) if "m896storm" in o), None)
            if index is not None:
                fmt.setValue(index)
        param(settings, "NatronParamFormatSize").set(RENDER_SIZE[0], RENDER_SIZE[1])
        camera = param(settings, "camera")
        ok = yield ("until", lambda: "/World/Cam" in options(camera), POLL_TIMEOUT_S)
        check(ok and choose(camera, "/World/Cam"), "the settings' Camera menu lists /World/Cam (%r)" % (options(camera),))
        renderer = param(settings, "defaultRenderer")
        require(choose(renderer, STORM_ID), "Storm is listed by the Default Renderer menu (%r)" % (options(renderer),))

        material = n["USDVolumeMaterial"]
        mode = param(material, "emissionMode")
        check(mode.getValue() == EMISSION_BLACKBODY, "the Explosion's USDVolumeMaterial is in Blackbody mode (got %r)"
              % mode.getValue())
        mode.setValue(EMISSION_BLACKBODY)
        intensity = param(material, "intensity")
        lit_intensity = intensity.getValue()
        require(lit_intensity > 0, "the Explosion's Blackbody Intensity is above 0 (got %g)" % lit_intensity)

        def render_storm(label):
            if os.path.exists(work_path):
                os.remove(work_path)
            started = time.monotonic()
            app.renderBlocking(writer, STORM_FRAME, STORM_FRAME)
            image = QImage(work_path) if os.path.isfile(work_path) else QImage()
            if image.isNull():
                for node in (render, settings, assign, material, n["GeoToUSD"], n["GeoFileCache"], writer):
                    message = node.getPersistentMessage() or ""
                    if message:
                        report("NOTE %s: %s" % (node.getScriptName(), message))
            require(not image.isNull(), "the %s Storm render of frame %d writes an image" % (label, STORM_FRAME))
            kept = os.path.join(OUT, "m896_pyro_explosion_storm_%s_f%d.png" % (label, STORM_FRAME))
            image.save(kept)
            image = image.convertToFormat(QImage.Format_ARGB32)
            stats = {"covered": 0, "warm": 0, "light": 0}
            for yy in range(0, image.height(), 2):
                for xx in range(0, image.width(), 2):
                    c = image.pixel(xx, yy)
                    if not (c >> 24) & 255:
                        continue
                    r, g, b = (c >> 16) & 255, (c >> 8) & 255, c & 255
                    stats["covered"] += 1
                    stats["light"] += r + g + b
                    if r > b:
                        stats["warm"] += 1
            report("NOTE %s Storm frame %d rendered in %.1f s: %d sampled pixels covered, %d of them warmer than blue, "
                   "summed RGB %d" % (label, STORM_FRAME, time.monotonic() - started, stats["covered"], stats["warm"],
                                      stats["light"]))
            return kept, stats

        yield ("sleep", SETTLE_MS)
        kept, lit = render_storm("blackbody")
        report("SHOT " + kept)
        check(lit["covered"] > 0, "the cached explosion covers pixels in the Storm render of frame %d" % STORM_FRAME)
        intensity.setValue(0.0)
        yield ("sleep", SETTLE_MS)
        _, dark = render_storm("no_emission")
        intensity.setValue(lit_intensity)
        gain = float(lit["light"] - dark["light"]) / max(lit["covered"], 1)
        check(gain > MIN_EMISSION_GAIN and lit["warm"] > dark["warm"],
              "the Blackbody emission brightens and warms the Storm render (mean RGB gain %.1f per covered pixel, "
              "wanted over %g; warm pixels %d, %d with Intensity 0)" % (gain, MIN_EMISSION_GAIN, lit["warm"], dark["warm"]))

        viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        py_viewer.seek(STORM_FRAME)
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        check(ok, "the viewer shows the Storm render")
        yield ("sleep", VIEWER_SETTLE_MS)
        for w in widgets_of("ViewerGL"):
            if w.isVisible():
                QTest.keyClick(w, Qt.Key_F)
                break
        yield from screenshot("m896_pyro_explosion_viewer_f%d.png" % STORM_FRAME)
        viewer.disconnectInput(0)
        for node in (writer, render, settings, merge, read):
            node.destroy()


    def undo_action():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = gt.menu_of(act)
                if menu is None or not act.text().replace("&", "").lower().startswith("edit"):
                    continue
                for a in menu.actions():
                    if a.text().replace("&", "").startswith("Undo"):
                        return hold(a)
        return None

    def undo_text():
        a = undo_action()
        return a.text().replace("&", "") if a is not None and a.isEnabled() else ""


    def timed_section(name):
        section(name)
        report("NOTE %s starts %.1f s into the run, the watchdog fires at %d s"
               % (name, time.monotonic() - run_started, WATCHDOG_S))

    def steps():
        timed_section("explosion toolset")
        n = run_explosion()
        solver = n["PyroSolver"]
        cache = n["GeoFileCache"]
        reflection_mode = param(solver, "advectionReflection").getValue()
        check(reflection_mode == REFLECTION_DISABLED, "the Explosion's PyroSolver has Advection Reflection Disabled (got %r)"
              % reflection_mode)
        param(solver, "useGpu").setValue(USE_GPU_OFF)
        param(solver, "voxelSize").setValue(VOXEL_SIZE)
        param(n["VolumeRasterizeAttributes"], "voxelSize").setValue(VOXEL_SIZE)
        mode = param(cache, "mode")
        check(mode.getValue() == MODE_SAVE, "the Explosion's GeoFileCache starts in Save To Disk")
        mode.setValue(MODE_SAVE)
        add_probe(n)
        require(app.saveProjectAs(project_path), "save the project to " + project_path)
        report("NOTE the GeoFileCache's Filename is %r, the project path %r"
               % (param(cache, "filename").getValue(), app.getProjectParam("projectPath").getValue()))

        timed_section("interactive solve")
        yield from view_on(cache)
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            if not (yield from show(frame)):
                break
        report("NOTE frames 1 to %d solved in the session in %.1f s" % (LAST_FRAME, time.monotonic() - started))
        interactive = yield from grids_over(n, 1, LAST_FRAME, "interactive", False)
        viewer.disconnectInput(0)

        timed_section("headless cache")
        yield from render_cache_in_background(n)
        yield from cancel_background_render(n)
        sizes = [os.path.getsize(p) for p in glob.glob(os.path.join(folder, "geo", "%s.v001.*.ngeo"
                                                                   % n["GeoFileCache"].getScriptName()))]
        report("NOTE %d cache files, %d to %d bytes" % (len(sizes), min(sizes or [0]), max(sizes or [0])))

        timed_section("cache fields")
        mode.setValue(MODE_LOAD)
        cached_frames = yield from grids_over(n, 1, LAST_FRAME, "cached", False)
        other_grids = {}
        differ = {}
        for frame in range(1, LAST_FRAME + 1):
            cached = cached_frames[frame]
            live = interactive[frame]
            if sorted(cached) != sorted(live):
                other_grids[frame] = (sorted(cached), sorted(live))
            changed = sorted(g for g in live if g in cached and cached[g] != live[g])
            if changed:
                differ[frame] = changed
        check(not other_grids, "every frame of the cache holds the interactive solve's grids (frame: (cached, wanted) %r)"
              % other_grids)
        check(not differ, "every cached grid of every frame hashes as the interactive solve's (differing: %r)" % differ)

        timed_section("corrupt cache")
        yield from corrupt_cache(n)

        timed_section("storm render")
        yield from storm_render(n)

        timed_section("guide")
        mode.setValue(MODE_SAVE)
        disturb = n["PyroDisturb"]
        param(disturb, "exportGuideField").setValue(True)
        guide = disturb.getScriptName() + "_guide"
        x, y = cache.getPosition()
        visualize = make("VolumeVisualize", x + 300, y)
        require(visualize.connectInput(0, cache), "connect the VolumeVisualize to the GeoFileCache")
        param(visualize, "guidesOnly").setValue(True)
        param(visualize, "group").setValue(guide)
        param(visualize, "mode").setValue(VISUALIZE_PLANE)
        param(visualize, "planeAxis").setValue(AXIS_Z)
        param(visualize, "planeOffset").setValue(0.5)
        yield from view_on(visualize)
        for frame in range(1, GUIDE_FRAME + 1):
            yield from show(frame)
        ok = yield ("until", lambda: geo_shown(GUIDE_FRAME) and flat_slice(bounds()), POLL_TIMEOUT_S)
        report("NOTE guide at frame %d: bounds %r" % (GUIDE_FRAME, prop("natronGeoBounds")))
        require(ok, "the solver's output holds %s: the VolumeVisualize draws a slice of it at frame %d" % (guide, GUIDE_FRAME))
        grids = yield from grids_at(n, GUIDE_FRAME, "guide")
        check(guide in grids, "the solver exports %s at frame %d (%r)" % (guide, GUIDE_FRAME, sorted(grids)))
        epoch = param(solver, "simulationEpoch")
        epoch_before = epoch.getValue()

        timed_section("solver edit")
        reflection = param(solver, "reflectionAmount")
        original = reflection.getValue()
        require(abs(original - EDITED_REFLECTION) > 1e-6, "Reflection Amount starts away from %g" % EDITED_REFLECTION)
        before = refreshes()
        with app.newUndoStep(EDIT_LABEL):
            reflection.setValue(EDITED_REFLECTION)
        QApplication.processEvents()
        ok = yield ("until", lambda: refreshes() > before and geo_shown(GUIDE_FRAME) and flat_slice(bounds()),
                    POLL_TIMEOUT_S)
        check(ok, "after the Reflection Amount edit the view draws the guide slice again (refreshes %d, was %d)"
              % (refreshes(), before))

        timed_section("undo")
        text = undo_text()
        check(EDIT_LABEL in text, "the Edit menu's Undo names %s (got %r)" % (EDIT_LABEL, text))
        a = undo_action()
        require(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu")
        before = refreshes()
        a.trigger()
        QApplication.processEvents()
        check(abs(reflection.getValue() - original) < 1e-6, "the undo restores Reflection Amount to %g (got %g)"
              % (original, reflection.getValue()))
        ok = yield ("until", lambda: refreshes() > before and geo_shown(GUIDE_FRAME) and flat_slice(bounds()),
                    POLL_TIMEOUT_S)
        report("NOTE guide after the undo: bounds %r, refreshes %d (was %d), error %r"
               % (prop("natronGeoBounds"), refreshes(), before, prop("natronSceneError")))
        check(ok, "after the undo the view draws a slice of %s at frame %d in a new refresh" % (guide, GUIDE_FRAME))
        message = visualize.getPersistentMessage() or ""
        check(message == "", "the VolumeVisualize carries no warning after the undo (got %r)" % message)
        grids = yield from grids_at(n, GUIDE_FRAME, "undone")
        check(guide in grids, "after the undo the solver exports %s at frame %d (%r)" % (guide, GUIDE_FRAME, sorted(grids)))
        check(epoch.getValue() == epoch_before, "the Simulation Epoch is unchanged, so nothing reset the simulation "
              "(%r, was %r)" % (epoch.getValue(), epoch_before))
        yield from screenshot("m896_pyro_explosion_guide_undo.png")
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
