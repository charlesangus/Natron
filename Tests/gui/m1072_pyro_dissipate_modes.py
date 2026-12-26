"""PyroDissipate's modes, goal tolerance, maximum limit and bound control, in the panel and in a solve.

A fresh PyroDissipate's panel shows exactly one of Dissipation Rate, Subtraction Rate, Lifespan and Half Life, the one
the row's Mode names, and Use Goal Tolerance, Use Maximum Limit and Use Bound Control enable the knobs they govern. The
panel is read as drawn: a knob's widgets carry its script name in bold at the start of their tooltip, and a disabled
knob draws its label and fields read-only rather than turning the widgets off.

Then a sphere of density is sourced at frame 1 only into a CPU PyroSolver with that PyroDissipate on its Forces input,
its density row in Lifespan mode bounded on Y from y = 0 up. Two VolumeWrangles keep the density above and below y = 0,
two VDBWrites render frame LAST_FRAME to uncompressed .vdb files, and the script reads each float grid's largest value
from them. The upper half must hold clearly less density than the lower half. Saves m1072_pyro_dissipate_modes.png.
"""
import os
import struct
import sys
import time
import traceback
import zlib

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 900
POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 300.0
SETTLE_MS = 700
LAST_FRAME = 12
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
FORCES_INPUT = 2
FRAME_RANGE_MANUAL = 2
COMPRESSION_NONE = 0
RANGE_TYPE_FRAME_RANGE = 1
ROW = "dissipate1"
MODE_PARAM = ROW + "Mode"
MODE_KNOBS = [ROW + "DissipationRate", ROW + "SubtractionRate", ROW + "Lifespan", ROW + "HalfLife"]
MODE_LIFESPAN = 2
LIFESPAN_S = 0.5
TOGGLES = [
    (ROW + "UseGoalTolerance", [ROW + "GoalTolerance"]),
    (ROW + "UseMaximumLimit", [ROW + "MaximumLimit"]),
    (ROW + "UseBoundControl", [ROW + "BoundDirection", ROW + "BoundRange", ROW + "BoundControlRamp"]),
]
BOUND_Y = 1
# The upper half must keep less than this share of the lower half's density.
DISSIPATED_SHARE = 0.8

VDB_MAGIC = 0x56444220
VDB_NODE_MASK_COMPRESSION = 222
VDB_COMPRESS_ZIP = 0x1
VDB_COMPRESS_ACTIVE_MASK = 0x2
VDB_COMPRESS_BLOSC = 0x4
# The kinds of the byte that starts each node's values: which inactive values and selection mask follow it.
VDB_ONE_INACTIVE = 2
VDB_MASK_NO_INACTIVE = 3
VDB_MASK_ONE_INACTIVE = 4
VDB_MASK_TWO_INACTIVE = 5
VDB_ALL_VALUES = 6
# The byte count of each map type's serialised data after its name.
VDB_MAP_BYTES = {"AffineMap": 128, "UnitaryMap": 128, "ScaleMap": 120, "UniformScaleMap": 120,
                 "ScaleTranslateMap": 144, "UniformScaleTranslateMap": 144, "TranslationMap": 24}


class VDBReader(object):
    """Reads an OpenVDB file's scalar float grids, as openvdb::io::Archive writes them."""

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

    def skip_transform(self):
        kind = self.string()
        if kind == "NonlinearFrustumMap":
            self.take(48 + 16)
            kind = self.string()
        if kind not in VDB_MAP_BYTES:
            raise ValueError("unknown transform map %r" % kind)
        self.take(VDB_MAP_BYTES[kind])

    def raw(self, nbytes, compression):
        if compression & (VDB_COMPRESS_ZIP | VDB_COMPRESS_BLOSC):
            stored = self.unpack("q")[0]
            if stored <= 0:
                return self.take(-stored)
            if compression & VDB_COMPRESS_BLOSC:
                raise ValueError("Blosc-compressed values cannot be read here")
            return zlib.decompress(self.take(stored))
        return self.take(nbytes)

    def values(self, mask, count, compression, half):
        """The values a node stores with readCompressedValues(), for the indices where mask is on.

        Inactive values are left out: with mask compression they are the background, its negation
        or up to two stored values, none of which an active-value range includes."""
        meta = self.unpack("b")[0] if self.version >= VDB_NODE_MASK_COMPRESSION else VDB_ALL_VALUES
        if meta in (VDB_ONE_INACTIVE, VDB_MASK_ONE_INACTIVE, VDB_MASK_TWO_INACTIVE):
            self.take(4)
        if meta == VDB_MASK_TWO_INACTIVE:
            self.take(4)
        if meta in (VDB_MASK_NO_INACTIVE, VDB_MASK_ONE_INACTIVE, VDB_MASK_TWO_INACTIVE):
            self.take(count // 8)
        active = [i for i in range(count) if mask[i >> 3] >> (i & 7) & 1]
        stored = count
        if compression & VDB_COMPRESS_ACTIVE_MASK and meta != VDB_ALL_VALUES:
            stored = len(active)
        size = 2 if half else 4
        buf = self.raw(stored * size, compression)
        if len(buf) != stored * size:
            raise ValueError("a node holds %d bytes, not %d" % (len(buf), stored * size))
        vals = struct.unpack("<%d%s" % (stored, "e" if half else "f"), buf)
        return list(vals) if stored != count else [vals[i] for i in active]

    def internal(self, levels, compression, half, tiles, leaves):
        """Reads one internal node's topology; appends its active tile values to tiles and counts its leaves."""
        count = 1 << (3 * levels[0])
        children = self.take(count // 8)
        mask = self.take(count // 8)
        tiles.extend(self.values(mask, count, compression, half))
        n = sum(bin(b).count("1") for b in children)
        for _ in range(n):
            if len(levels) == 2:
                self.take((1 << (3 * levels[1])) // 8)
                leaves.append(levels[1])
            else:
                self.internal(levels[1:], compression, half, tiles, leaves)

    def grid(self, levels, half, block_at):
        compression = self.unpack("I")[0]
        self.skip_meta()
        self.skip_transform()
        if self.unpack("i")[0] != 1:
            raise ValueError("a tree with more than one buffer")
        background = self.unpack("f")[0]
        found = [background]
        num_tiles, num_children = self.unpack("II")
        for _ in range(num_tiles):
            _x, _y, _z, value, on = self.unpack("iiifb")
            if on:
                found.append(value)
        leaves = []
        for _ in range(num_children):
            self.take(12)
            self.internal(levels, compression, half, found, leaves)
        if self.at != block_at:
            raise ValueError("the topology ends at byte %d, not at the buffers' %d" % (self.at, block_at))
        for log2 in leaves:
            count = 1 << (3 * log2)
            found.extend(self.values(self.take(count // 8), count, compression, half))
        return max(found)

    def maxima(self):
        """{grid name: largest of its background and active values} for each scalar float grid."""
        magic, self.version = self.unpack("qI")
        if magic != VDB_MAGIC:
            raise ValueError("not an OpenVDB file")
        self.unpack("II")
        if not self.unpack("b")[0]:
            raise ValueError("a file without grid offsets")
        self.take(36)
        self.skip_meta()
        found = {}
        for _ in range(self.unpack("i")[0]):
            name = self.string()
            kind = self.string()
            self.string()
            grid_at, block_at, end_at = self.unpack("qqq")
            half = kind.endswith("_HalfFloat")
            parts = kind[:-len("_HalfFloat")].split("_") if half else kind.split("_")
            if len(parts) > 3 and parts[:2] == ["Tree", "float"]:
                self.at = grid_at
                value = self.grid([int(p) for p in parts[2:]], half, block_at)
                if self.at != end_at:
                    raise ValueError("grid %s ends at byte %d, not %d" % (name, self.at, end_at))
                found[name.split("\x1e")[0]] = value
            self.at = end_at
        return found


def vdb_maxima(path):
    with open(path, "rb") as f:
        return VDBReader(f.read()).maxima()


try:
    import faulthandler

    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QLabel, QWidget

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    folder = os.path.join(OUT, "m1072-pyro-dissipate-modes")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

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
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    dissipate = make("PyroDissipate", 200, 200)

    def node_graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def open_panel(node):
        view = node_graph_view()
        if view is None:
            return
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QWidget):
                    if gt.class_name(w) == "LineEdit" and w.text() == label:
                        return hold(panel)
            except RuntimeError:
                continue
        return None

    def drawn_widgets(panel, name, labels=False):
        """The visible widgets of the knob named name in panel, its label too when labels is set."""
        out = []
        try:
            kids = panel.findChildren(QWidget)
        except RuntimeError:
            return out
        tag = "<b>%s</b>" % name
        for w in kids:
            try:
                if (isinstance(w, QLabel) and not labels) or tag not in (w.toolTip() or "")[:200]:
                    continue
                if w.isVisible():
                    out.append(w)
            except RuntimeError:
                continue
        return out

    def drawn(panel, name):
        return bool(drawn_widgets(panel, name))

    def draws_enabled(w):
        # Value fields and labels follow a disabled knob through their readOnly property, which also greys them; a
        # choice menu keeps no Qt-visible state, so its label tells.
        return w.isEnabled() and not w.property("readOnly")

    def drawn_enabled(panel, name):
        widgets = drawn_widgets(panel, name, labels=True)
        return bool(widgets) and all(draws_enabled(w) for w in widgets)

    def panel_checks():
        section("panel")
        open_panel(dissipate)
        param(dissipate, ROW).setOpened(True)
        ok = yield ("until", lambda: panel_of(dissipate) is not None, POLL_TIMEOUT_S)
        require(ok, "the PyroDissipate's settings panel is open")
        mode = param(dissipate, MODE_PARAM)
        for m in range(len(MODE_KNOBS)):
            mode.setValue(m)
            yield ("sleep", SETTLE_MS)
            panel = panel_of(dissipate)
            require(panel is not None, "the PyroDissipate's settings panel stays open")
            shown = [name for name in MODE_KNOBS if drawn(panel, name)]
            check(shown == [MODE_KNOBS[m]], "Mode %d draws only %s (drawn: %r)" % (m, MODE_KNOBS[m], shown))
            visible = [name for name in MODE_KNOBS if param(dissipate, name).getIsVisible()]
            check(visible == [MODE_KNOBS[m]], "Mode %d leaves only %s visible (visible: %r)" % (m, MODE_KNOBS[m], visible))
        mode.setValue(0)

        for toggle, governed in TOGGLES:
            for name in governed:
                check(not param(dissipate, name).getIsEnabled(), "%s is disabled while %s is off" % (name, toggle))
            param(dissipate, toggle).setValue(True)
            yield ("sleep", SETTLE_MS)
            panel = panel_of(dissipate)
            require(panel is not None, "the PyroDissipate's settings panel stays open")
            for name in governed:
                check(param(dissipate, name).getIsEnabled(), "%s is enabled once %s is on" % (name, toggle))
                check(drawn_enabled(panel, name), "%s is drawn enabled once %s is on" % (name, toggle))
            param(dissipate, toggle).setValue(False)
            yield ("sleep", SETTLE_MS)
            panel = panel_of(dissipate)
            require(panel is not None, "the PyroDissipate's settings panel stays open")
            for name in governed:
                check(not param(dissipate, name).getIsEnabled(), "%s is disabled once %s is off again" % (name, toggle))
                check(not drawn_enabled(panel, name), "%s is drawn disabled once %s is off again" % (name, toggle))
        shot("m1072_pyro_dissipate_modes.png")

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SHAPE_SPHERE)
    param(sphere, "sphereRadius").setValue(SPHERE_RADIUS)
    source = make("PyroSource", 0, 100)
    require(source.connectInput(0, sphere), "connect the GeoPrimitive into the PyroSource")
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("density temperature")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)

    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    param(solver, "limitSourceRange").setValue(True)
    param(solver, "rangeType").setValue(RANGE_TYPE_FRAME_RANGE)
    param(solver, "sourceFrameRange").set(1, 1)
    param(solver, "cycleLength").setValue(10 * LAST_FRAME)

    def half(label, keep_upper, x):
        wrangle = make("VolumeWrangle", x, 400)
        require(wrangle.connectInput(0, solver), "connect the PyroSolver into the %s VolumeWrangle" % label)
        cut = "@P.y < 0" if keep_upper else "@P.y >= 0"
        param(wrangle, "snippet").setValue("if (%s) { @density = 0; }" % cut)
        write = make("VDBWrite", x, 500)
        require(write.connectInput(0, wrangle), "connect the %s VolumeWrangle into its VDBWrite" % label)
        param(write, "compression").setValue(COMPRESSION_NONE)
        param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)
        param(write, "firstFrame").setValue(LAST_FRAME)
        param(write, "lastFrame").setValue(LAST_FRAME)
        return write

    upper_write = half("upper", True, 200)
    lower_write = half("lower", False, 400)
    to_usd = make("GeoToUSD", 0, 500)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 600)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_error():
        v = view()
        return v.property("natronSceneError") if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

    def now_ms():
        return int(time.time() * 1000)

    def shown(frame, asked_ms):
        return app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn()

    def show(frame, asked_ms=None):
        # Seeking to the frame the timeline already holds redraws nothing, so a caller in that
        # case passes the time of the change that does make the view sync.
        asked_ms = now_ms() if asked_ms is None else asked_ms
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        check(ok, "the scene view shows frame %d (%r)" % (frame, scene_error()))

    def write_maxima(write, label):
        """Renders frame LAST_FRAME through write and returns {grid name: largest value}."""
        path = os.path.join(folder, "%s.%04d.vdb" % (label, LAST_FRAME))
        param(write, "filename").setValue(os.path.join(folder, label + ".####.vdb"))
        app.render(write, LAST_FRAME, LAST_FRAME)
        state = {"maxima": {}, "error": None}

        def written():
            if not os.path.exists(path) or os.path.getsize(path) == 0:
                return False
            # The poll swallows a predicate's exceptions, so a file the reader rejects is kept
            # here to be reported rather than lost to the timeout.
            try:
                state["maxima"] = vdb_maxima(path)
            except (ValueError, struct.error) as e:
                state["error"] = "%s: %s" % (type(e).__name__, e)
                return False
            state["error"] = None
            return bool(state["maxima"])

        ok = yield ("until", written, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, directory %r, reader error %r"
                   % (write.getPersistentMessage(), sorted(os.listdir(folder)), state["error"]))
        require(ok, "the VDBWrite writes %s holding float grids" % os.path.basename(path))
        for name in sorted(state["maxima"]):
            report("NOTE %s %s is at most %.4f" % (label, name, state["maxima"][name]))
        return state["maxima"]

    def steps():
        yield from panel_checks()

        section("setup")
        param(dissipate, MODE_PARAM).setValue(MODE_LIFESPAN)
        param(dissipate, ROW + "Lifespan").setValue(LIFESPAN_S)
        param(dissipate, ROW + "UseBoundControl").setValue(True)
        param(dissipate, ROW + "BoundDirection").setValue(BOUND_Y)
        # A range without width is a step: the whole upper half dissipates, the lower half not at all.
        param(dissipate, ROW + "BoundRange").set(0.0, 0.0)
        require(solver.connectInput(FORCES_INPUT, dissipate), "connect the PyroDissipate into the PyroSolver Forces input")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("solve")
        started = time.monotonic()
        yield from show(1, connected_ms)
        for frame in range(2, LAST_FRAME + 1):
            yield from show(frame)
        report("NOTE frames 1 to %d solved in %.2f s" % (LAST_FRAME, time.monotonic() - started))

        section("density at frame %d" % LAST_FRAME)
        upper = (yield from write_maxima(upper_write, "upper")).get("density")
        require(upper is not None, "the upper half exports a density volume")
        lower = (yield from write_maxima(lower_write, "lower")).get("density")
        require(lower is not None, "the lower half exports a density volume")
        check(lower > 0.0, "the lower half, outside the bound, keeps density (largest %.4f)" % lower)
        check(upper < DISSIPATED_SHARE * lower,
              "the bound dissipates the upper half only: largest %.4f above y = 0 against %.4f below" % (upper, lower))
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
