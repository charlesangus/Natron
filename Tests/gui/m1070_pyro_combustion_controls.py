"""Combustion control fields on a PyroSolver: a PyroSource of flame alone, rasterised into a CPU PyroSolver that burns it.

The Density control set is toggled from Python and its knobs' enabled states are checked: Use Density Control Field is
enabled only while Create Flame Field and Emit Density From Flame are on, the rest of the set only while Use is on too,
and Density Control Ramp only while Remap Density Control Field is also on. The Temperature and Expansion sets follow
Emit Temperature From Flame and Add Expansion the same way.

Then LAST_FRAME frames are solved with Use Density Control Field on and Density Control Field set to temperature, which
nothing emits, so it is 0 everywhere and the smoke from flame is scaled to nothing. A VDBWrite renders frame LAST_FRAME
to an uncompressed .vdb file whose largest density must be about 0. The same frames are solved again with Use Density
Control Field off, and the density must then be clearly above 0. Saves m1070_pyro_combustion_controls_f8.png.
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
LAST_FRAME = 8
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
SHAPE_SPHERE = 3
USE_GPU_OFF = 2
# PyroSource's Attribute menu: Custom, then the common attributes in order.
ATTRIBUTE_FLAME = 3
FRAME_RANGE_MANUAL = 2
COMPRESSION_NONE = 0
# Density scaled by a control of 0 everywhere, against the smoke a flame of 1 leaves uncontrolled.
NO_DENSITY = 1e-6
SOME_DENSITY = 1e-2
OUTPUT_TOGGLES = {"Density": "emitDensityFromFlame", "Temperature": "emitTemperatureFromFlame", "Expansion": "addExpansion"}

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


def control_names(x):
    lower = x[0].lower() + x[1:]
    return {"use": "use%sControlField" % x, "field": "%sControlField" % lower, "range": "%sControlRange" % lower,
            "compute": "compute%sControlRange" % x, "remap": "remap%sControlField" % x, "ramp": "%sControlRamp" % lower}


try:
    import faulthandler

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    folder = os.path.join(OUT, "m1070-pyro-combustion-controls")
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

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").setValue(SHAPE_SPHERE)
    param(sphere, "sphereRadius").setValue(SPHERE_RADIUS)
    source = make("PyroSource", 0, 100)
    require(source.connectInput(0, sphere), "connect the GeoPrimitive into the PyroSource")
    param(source, "attributes").setValue(1)
    param(source, "attribute1Attribute").setValue(ATTRIBUTE_FLAME)
    param(source, "attribute1DefaultValue").setValue(1.0)
    raster = make("VolumeRasterizeAttributes", 0, 200)
    require(raster.connectInput(0, source), "connect the PyroSource into the VolumeRasterizeAttributes")
    param(raster, "attributes").setValue("flame")
    param(raster, "voxelSize").setValue(VOXEL_SIZE)

    solver = make("PyroSolver", 0, 300)
    require(solver.connectInput(0, raster), "connect the VolumeRasterizeAttributes into the PyroSolver Sourcing input")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    param(solver, "source1SourceVolume").setValue("flame")
    param(solver, "source1TargetField").setValue("flame")
    param(solver, "createFlameField").setValue(True)
    param(solver, "emitDensityFromFlame").setValue(True)

    write = make("VDBWrite", 200, 400)
    require(write.connectInput(0, solver), "connect the PyroSolver into the VDBWrite")
    param(write, "compression").setValue(COMPRESSION_NONE)
    param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)
    param(write, "firstFrame").setValue(LAST_FRAME)
    param(write, "lastFrame").setValue(LAST_FRAME)
    to_usd = make("GeoToUSD", 0, 400)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 500)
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

    def write_maxima(label):
        """Renders frame LAST_FRAME through the VDBWrite and returns {grid name: largest value}."""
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
            report("NOTE %s %s is at most %.6f" % (label, name, state["maxima"][name]))
        return state["maxima"]

    def solve_all():
        for frame in range(2, LAST_FRAME + 1):
            yield from show(frame)

    def expect_enabled(x, use, controlled, ramp, when):
        names = control_names(x)
        check(param(solver, names["use"]).getIsEnabled(0) == use,
              "%s is %s %s" % (names["use"], "enabled" if use else "disabled", when))
        for key in ("field", "range", "compute", "remap"):
            check(param(solver, names[key]).getIsEnabled(0) == controlled,
                  "%s is %s %s" % (names[key], "enabled" if controlled else "disabled", when))
        check(param(solver, names["ramp"]).getIsEnabled(0) == ramp,
              "%s is %s %s" % (names["ramp"], "enabled" if ramp else "disabled", when))

    def check_enabled_states():
        for toggle in ("emitTemperatureFromFlame", "addExpansion"):
            param(solver, toggle).setValue(False)
        density = control_names("Density")
        expect_enabled("Density", True, False, False, "with Use Density Control Field off")
        param(solver, density["use"]).setValue(True)
        expect_enabled("Density", True, True, False, "with Use Density Control Field on")
        param(solver, density["remap"]).setValue(True)
        expect_enabled("Density", True, True, True, "with Remap Density Control Field on too")
        param(solver, "emitDensityFromFlame").setValue(False)
        expect_enabled("Density", False, False, False, "with Emit Density From Flame off")
        param(solver, "emitDensityFromFlame").setValue(True)
        expect_enabled("Density", True, True, True, "with Emit Density From Flame back on")
        param(solver, density["remap"]).setValue(False)
        param(solver, density["use"]).setValue(False)
        expect_enabled("Density", True, False, False, "with Use and Remap Density Control Field off again")

        for x in ("Temperature", "Expansion"):
            names = control_names(x)
            toggle = OUTPUT_TOGGLES[x]
            param(solver, names["use"]).setValue(True)
            expect_enabled(x, False, False, False, "with %s off" % toggle)
            param(solver, toggle).setValue(True)
            expect_enabled(x, True, True, False, "with %s on" % toggle)
            param(solver, "createFlameField").setValue(False)
            expect_enabled(x, False, False, False, "with Create Flame Field off")
            param(solver, "createFlameField").setValue(True)
            param(solver, toggle).setValue(False)
            param(solver, names["use"]).setValue(False)

    def steps():
        section("enabled states")
        check_enabled_states()

        section("setup")
        connected_ms = now_ms()
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("density controlled by temperature")
        density = control_names("Density")
        param(solver, density["use"]).setValue(True)
        param(solver, density["field"]).setValue("temperature")
        yield from show(1, connected_ms)
        yield from solve_all()
        yield ("sleep", SETTLE_MS)
        shot("m1070_pyro_combustion_controls_f8.png")
        controlled = yield from write_maxima("controlled")
        flame = controlled.get("flame")
        if flame is not None:
            check(flame > 0.0, "the solve holds flame (largest %.4f)" % flame)
        # A density of 0 everywhere may be written as no grid at all; the uncontrolled solve below
        # requires the grid, so a broken export still fails there.
        smoke = controlled.get("density", 0.0)
        check(smoke <= NO_DENSITY,
              "a temperature of 0 as the density control leaves no smoke from flame (largest %.6f)" % smoke)

        section("the same solve without the control")
        yield from show(1)
        param(solver, density["use"]).setValue(False)
        # The view syncs only when the scene it is handed changes, so the new solve is waited for
        # from frame 2 on, each seek making a sync.
        yield from solve_all()
        uncontrolled = (yield from write_maxima("uncontrolled")).get("density")
        require(uncontrolled is not None, "the uncontrolled solve exports a density volume")
        check(uncontrolled > SOME_DENSITY,
              "without the control the flame leaves smoke (largest %.6f)" % uncontrolled)
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
