"""The Pyro toolsets build their networks from the node graph, each as one undo step.

Each toolset is run as the graph's own creation runs it (createNodeInGraph). The plume toolsets (Smoke, Fire,
Explosion, Color Smoke) must build an emitter sphere -> PyroSource -> VolumeRasterizeAttributes -> PyroSolver with their
microsolvers chained into its Forces input, then GeoFileCache -> (Explosion: VolumeWrangle -> VolumeBlur) -> GeoToUSD
-> USDAssignMaterial with a USDVolumeMaterial on its Material input. Their solvers are switched to the CPU, which is
deterministic and needs no device. A probe VolumeWrangle after each GeoFileCache writes, on the density's voxels,
wy = density * P.y and rh, the distance from the Y axis of the voxels whose density is above PROBE_DENSITY; a VDBWrite
renders it to an uncompressed .vdb file that the script reads for each float grid's largest value and its sum over the
active voxels.

Checks:
  - Smoke:       its nodes and links; its density centroid (the sum of wy over that of the density) rises by more
                 than MIN_RISE from frame 1 to frame LAST_FRAME;
  - Fire:        its nodes and links; it holds density at frame LAST_FRAME; a Storm render of frame LAST_FRAME through
                 a camera stage, against the same render with every emission at 0, lights pixels, none outside the
                 volume's footprint, and fewer than MAX_LIT_SHARE of the footprint's, so its cooler smoke stays dark;
  - Explosion:   its nodes and links; from frame 1 to EARLY_FRAME the largest rh grows more than the Fire's does; its
                 density sum at LAST_FRAME is above the Fire's; its largest temperature at LAST_FRAME is below
                 COOLED_SHARE of the one at BURST_FRAME;
  - Color Smoke: its nodes and links; it exports Cd;
  - Collision and Cache with no PyroSolver selected create nothing, leave the undo history as it was and post a
    notification; with the Smoke's solver selected, Collision feeds its Collision input from a VDBFromPolygons and
    Cache puts a GeoFileCache between the solver and what read it;
  - Smoke run again with a GeoPrimitive cube selected emits from that cube, creating no sphere, under new names;
  - with a GeoPrimitive on the second Smoke's Collision input, Collision wraps it in a VDBFromPolygons; run again,
    it creates nothing and leaves the undo history;
  - the Edit menu's Undo names each toolset, and one undo removes each network and restores what Collision and Cache
    reconnected;
  - inside a Group, getContainerGroup() names the Group (None at the root), and Cache on the Group's PyroSolver
    creates its GeoFileCache in the Group, between the solver and the Group's reader, leaving a root solver of the
    same name and its reader alone, under a file name that a root cache of the same name does not share; Collision
    on that solver builds its collider network in the Group too; one undo removes each.
Screenshots of the viewer on each toolset's USDAssignMaterial at frame LAST_FRAME: m895_pyro_toolsets_<name>.png for
smoke, fire, explosion, color_smoke, collision (the Smoke with its collider) and cache (the same after Cache).

Usage: Tests/gui/run-gui-test.sh Tests/gui/m895_pyro_toolsets.py
"""
import os
import struct
import sys
import time
import traceback
import zlib

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 2400
POLL_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 600.0
NOTIFY_TIMEOUT_S = 10.0
ACTIVATE_TIMEOUT_S = 10.0
MAX_PANES = 40
ROOT_GRAPH_TAB = "Node Graph"
SOLVER_ID = "PyroSolver"
SHARED_SOLVER_NAME = "groupCacheSolver"
SETTLE_MS = 700
LAST_FRAME = 24
EARLY_FRAME = 12
BURST_FRAME = 3
VOXEL_SIZE = 0.1
USE_GPU_OFF = 2
SOURCING_INPUT = 0
COLLISION_INPUT = 1
FORCES_INPUT = 2
MATERIAL_INPUT = 1
SHAPE_CUBE = 2
FRAME_RANGE_MANUAL = 2
COMPRESSION_NONE = 0
EMISSION_GRID = 0
PROBE_DENSITY = 0.01
MIN_RISE = 2 * VOXEL_SIZE
COOLED_SHARE = 0.9
PROBE_SNIPPET = ("@wy = @density * @P.y;\n"
                 "@rh = 0.0;\n"
                 "if (@density > %g) { @rh = sqrt(@P.x * @P.x + @P.z * @P.z); }" % PROBE_DENSITY)

RENDER_SIZE = (480, 270)
STORM_ID = "HdStormRendererPlugin"
# A pixel is lit when its 8-bit channels sum above the dark render's by more than LIT_SUM; the
# footprint is where the dark render's alpha is above 0, grown by MARGIN pixels.
LIT_SUM = 30
MARGIN = 3
MAX_LIT_SHARE = 0.9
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
        double3 xformOp:translate = (0, 1, 14)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
"""

TOOLSETS = {
    "smoke": ("PyroSmokeToolset", "Smoke"),
    "fire": ("PyroFireToolset", "Fire"),
    "explosion": ("PyroExplosionToolset", "Explosion"),
    "color_smoke": ("PyroColorSmokeToolset", "Color Smoke"),
    "collision": ("PyroCollisionToolset", "Collision"),
    "cache": ("PyroCacheToolset", "Cache"),
}
PLUME_FORCES = {
    "smoke": ["PyroBuoyancy", "PyroDissipate", "PyroDisturb"],
    "fire": ["PyroBuoyancy", "PyroDissipate", "PyroTurbulence"],
    "explosion": ["PyroBuoyancy", "PyroDissipate", "PyroDisturb", "PyroShred", "PyroSharpen"],
    "color_smoke": ["PyroBuoyancy", "PyroDissipate", "PyroDisturb", "PyroDiffuse"],
}
PLUME_POST = {"explosion": ["VolumeWrangle", "VolumeBlur"]}
PLUME_CHAIN = ["PyroSource", "VolumeRasterizeAttributes", "PyroSolver", "GeoFileCache"]
PLUME_TAIL = ["GeoToUSD", "USDVolumeMaterial", "USDAssignMaterial"]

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
        """Reads one internal node's topology; appends its active tiles to tiles as (value, voxel count) and
        counts its leaves."""
        count = 1 << (3 * levels[0])
        children = self.take(count // 8)
        mask = self.take(count // 8)
        weight = 1 << (3 * sum(levels[1:]))
        tiles.extend((v, weight) for v in self.values(mask, count, compression, half))
        n = sum(bin(b).count("1") for b in children)
        for _ in range(n):
            if len(levels) == 2:
                self.take((1 << (3 * levels[1])) // 8)
                leaves.append(levels[1])
            else:
                self.internal(levels[1:], compression, half, tiles, leaves)

    def grid(self, levels, half, block_at):
        """(largest of the background and the active values, sum of the active values over their voxels)."""
        compression = self.unpack("I")[0]
        self.skip_meta()
        self.skip_transform()
        if self.unpack("i")[0] != 1:
            raise ValueError("a tree with more than one buffer")
        background = self.unpack("f")[0]
        found = []
        num_tiles, num_children = self.unpack("II")
        for _ in range(num_tiles):
            _x, _y, _z, value, on = self.unpack("iiifb")
            if on:
                found.append((value, 1 << (3 * sum(levels))))
        leaves = []
        for _ in range(num_children):
            self.take(12)
            self.internal(levels, compression, half, found, leaves)
        if self.at != block_at:
            raise ValueError("the topology ends at byte %d, not at the buffers' %d" % (self.at, block_at))
        for log2 in leaves:
            count = 1 << (3 * log2)
            found.extend((v, 1) for v in self.values(self.take(count // 8), count, compression, half))
        return max([background] + [v for v, _ in found]), sum(v * w for v, w in found)

    def stats(self):
        """{grid name: (largest value, sum)} for each scalar float grid."""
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


def vdb_stats(path):
    with open(path, "rb") as f:
        return VDBReader(f.read()).stats()


try:
    import faulthandler

    import NatronGui
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QFocusEvent, QImage, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    import notification_common as nc
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, widgets_of

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    folder = os.path.join(OUT, "m895-pyro-toolsets")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    gui_app = NatronGui.natron.getGuiInstance(0)
    require(gui_app is not None, "natron.getGuiInstance(0) returns the main window's app")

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

    def name_of(node):
        return node.getScriptName() if node is not None else None

    def input_name(node, i):
        return name_of(node.getInput(i))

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

    # ---- toolsets and their networks

    # The builders are wrapped so that a toolset's traceback lands in this test's report.
    import pyroToolsets

    toolset_errors = []

    def capturing(build):
        def wrapper(*args, **kwargs):
            try:
                return build(*args, **kwargs)
            except Exception:
                toolset_errors.append(traceback.format_exc())
                raise
        return wrapper

    for builder in ("build_plume", "add_collision", "add_cache"):
        setattr(pyroToolsets, builder, capturing(getattr(pyroToolsets, builder)))

    def run_toolset(key, selected=None):
        """Runs the toolset as the graph's creation does, with selected (a node or None) the only selection;
        returns {plugin ID: [nodes]} of the nodes it created."""
        plugin_id, _ = TOOLSETS[key]
        require(plugin_id in NatronGui.natron.getPluginIDs(), "the %s toolset is registered" % plugin_id,
                plugin_problem(plugin_id))
        gui_app.clearSelection()
        if selected is not None:
            gui_app.selectNode(selected, True)
        before = node_names()
        del toolset_errors[:]
        gui_app.createNodeInGraph(plugin_id)
        check(not toolset_errors, "the %s toolset builds without raising%s"
              % (plugin_id, (": " + toolset_errors[-1]) if toolset_errors else ""))
        gt.close_all_panels()
        gui_app.clearSelection()
        created = {}
        for name in sorted(node_names() - before):
            node = app.getNode(name)
            created.setdefault(node.getPluginID(), []).append(node)
        report("NOTE %s created %r" % (key, dict((k, [name_of(n) for n in v]) for k, v in created.items())))
        return created

    def only(created, plugin_id, label):
        nodes = created.get(plugin_id, [])
        require(len(nodes) == 1, "%s creates one %s (got %d)" % (label, plugin_id, len(nodes)))
        return nodes[0]

    def check_plume(key, created, emitter_id="GeoPrimitive"):
        """Checks the plume network's node types and links; returns {role: node}."""
        label = TOOLSETS[key][1]
        forces = PLUME_FORCES[key]
        post = PLUME_POST.get(key, [])
        wanted = sorted(([emitter_id] if emitter_id else []) + PLUME_CHAIN + forces + post + PLUME_TAIL)
        got = sorted(i for i, nodes in created.items() for _ in nodes)
        require(got == wanted, "%s builds %r (got %r)" % (label, wanted, got))
        n = dict((i, only(created, i, label)) for i in set(wanted) if wanted.count(i) == 1)
        if emitter_id:
            check(input_name(n["PyroSource"], 0) == name_of(n[emitter_id]), "%s: the PyroSource reads the sphere" % label)
            check(param(n[emitter_id], "type").getValue() == 3, "%s: the emitter is a sphere" % label)
        check(input_name(n["VolumeRasterizeAttributes"], 0) == name_of(n["PyroSource"]),
              "%s: the VolumeRasterizeAttributes reads the PyroSource" % label)
        solver = n["PyroSolver"]
        check(input_name(solver, SOURCING_INPUT) == name_of(n["VolumeRasterizeAttributes"]),
              "%s: the PyroSolver sources the rasterised points" % label)
        check(input_name(solver, FORCES_INPUT) == name_of(n[forces[-1]]),
              "%s: the PyroSolver's Forces input reads the last microsolver, %s" % (label, forces[-1]))
        for upstream, downstream in zip(forces, forces[1:]):
            check(input_name(n[downstream], 0) == name_of(n[upstream]),
                  "%s: %s chains after %s" % (label, downstream, upstream))
        check(n[forces[0]].getInput(0) is None, "%s: %s heads the microsolver chain" % (label, forces[0]))
        chain = ["PyroSolver", "GeoFileCache"] + post + ["GeoToUSD", "USDAssignMaterial"]
        for upstream, downstream in zip(chain, chain[1:]):
            check(input_name(n[downstream], 0) == name_of(n[upstream]), "%s: %s reads %s" % (label, downstream, upstream))
        assign = n["USDAssignMaterial"]
        check(input_name(assign, MATERIAL_INPUT) == name_of(n["USDVolumeMaterial"]),
              "%s: the USDAssignMaterial's Material input is the USDVolumeMaterial" % label)
        check(param(assign, "primPattern").getValue() == param(n["GeoToUSD"], "pathPrefix").getValue(),
              "%s: the material is bound to the GeoToUSD's prims" % label)
        param(solver, "useGpu").setValue(USE_GPU_OFF)
        return n

    def add_probe(key, n):
        """A probe VolumeWrangle and VDBWrite after the network's GeoFileCache."""
        cache = n["GeoFileCache"]
        x, y = cache.getPosition()
        probe = make("VolumeWrangle", x - 300, y)
        require(probe.connectInput(0, cache), "connect the probe to the %s GeoFileCache" % key)
        param(probe, "iterateOver").setValue("density")
        param(probe, "createMissingGrids").setValue(True)
        param(probe, "snippet").setValue(PROBE_SNIPPET)
        write = make("VDBWrite", x - 300, y + 80)
        require(write.connectInput(0, probe), "connect the %s VDBWrite to the probe" % key)
        param(write, "compression").setValue(COMPRESSION_NONE)
        param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)
        n["probe"] = probe
        n["write"] = write

    def stats_at(key, n, frame):
        """Renders frame through the network's VDBWrite; returns {grid name: (largest, sum)}."""
        write = n["write"]
        label = "%s_f%d" % (key, frame)
        path = os.path.join(folder, "%s.%04d.vdb" % (label, frame))
        param(write, "filename").setValue(os.path.join(folder, label + ".####.vdb"))
        param(write, "firstFrame").setValue(frame)
        param(write, "lastFrame").setValue(frame)
        started = time.monotonic()
        # Blocking, so the render has finished before the next knob change or render starts.
        app.renderBlocking(write, frame, frame)
        state = {"stats": {}, "error": None}

        def written():
            if not os.path.exists(path) or os.path.getsize(path) == 0:
                return False
            # The poll swallows a predicate's exceptions, so a file the reader rejects is kept
            # here to be reported rather than lost to the timeout.
            try:
                state["stats"] = vdb_stats(path)
            except (ValueError, struct.error) as e:
                state["error"] = "%s: %s" % (type(e).__name__, e)
                return False
            state["error"] = None
            return bool(state["stats"])

        ok = yield ("until", written, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, solver message %r, reader error %r"
                   % (write.getPersistentMessage(), n["PyroSolver"].getPersistentMessage(), state["error"]))
        require(ok, "the %s VDBWrite writes frame %d holding float grids" % (key, frame))
        report("NOTE %s frame %d written in %.1f s: %s" % (key, frame, time.monotonic() - started, ", ".join(
            "%s max %.4f sum %.4f" % (g, v[0], v[1]) for g, v in sorted(state["stats"].items()))))
        return state["stats"]

    def grid(stats, name, key, frame):
        v = stats.get(name)
        require(v is not None, "%s exports %s at frame %d" % (key, name, frame))
        return v

    def centroid_y(stats, key, frame):
        density = grid(stats, "density", key, frame)[1]
        require(density > 0.0, "%s holds density at frame %d (sum %.4f)" % (key, frame, density))
        return grid(stats, "wy", key, frame)[1] / density

    # ---- the scene view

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

    def show(frame, asked_ms):
        py_viewer.seek(frame)
        ok = yield ("until", lambda: (app.timelineGetTime() == frame and synced_at_ms() >= asked_ms
                                      and scene_drawn()), POLL_TIMEOUT_S)
        check(ok, "the scene view shows frame %d (%r)" % (frame, scene_error()))

    def view_node(node):
        """Shows node in the viewer at frame LAST_FRAME."""
        asked = now_ms()
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to %s" % name_of(node))
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        yield from show(LAST_FRAME, asked)

    def screenshot(key):
        yield ("sleep", SETTLE_MS)
        modal = QApplication.activeModalWidget()
        require(modal is None, "no modal dialog is open for the %s screenshot (%r)" % (key, modal.windowTitle() if modal else None))
        shot("m895_pyro_toolsets_%s.png" % key)

    # ---- the Edit menu's undo

    def edit_menu_actions():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = gt.menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    return menu.actions()
        return []

    def undo_action():
        for a in edit_menu_actions():
            if a.text().replace("&", "").startswith("Undo"):
                return a
        return None

    def undo_text():
        a = undo_action()
        return a.text().replace("&", "") if a is not None and a.isEnabled() else ""

    def undo_network(key, names):
        """Undoes the toolset's step: the Edit menu names it, and every node it made goes."""
        label = TOOLSETS[key][1]
        text = undo_text()
        check(label in text, "the Edit menu's Undo names %s (got %r)" % (label, text))
        a = undo_action()
        require(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu")
        a.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: not (set(names) & node_names()), POLL_TIMEOUT_S)
        check(ok, "one undo removes the %s network (left %r)" % (label, sorted(set(names) & node_names())))

    def names_of(created):
        return [name_of(node) for nodes in created.values() for node in nodes]

    # ---- the Storm render of the Fire

    def storm_render(fire):
        stage_path = os.path.join(folder, "camera.usda")
        with open(stage_path, "w") as f:
            f.write(STAGE)
        x, y = fire["USDAssignMaterial"].getPosition()
        read = make("USDRead", x + 300, y)
        merge = make("USDMerge", x + 150, y + 80)
        settings = make("USDRenderSettings", x + 150, y + 160)
        render = make("USDRender", x + 150, y + 240)
        param(read, "filename").setValue(stage_path)
        require(merge.connectInput(0, read), "connect the USDMerge to the camera stage")
        require(merge.connectInput(1, fire["USDAssignMaterial"]), "connect the USDMerge to the Fire's USDAssignMaterial")
        require(settings.connectInput(0, merge), "connect the USDRenderSettings to the USDMerge")
        require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")
        writer_path = os.path.join(folder, "fire_storm_work.png")
        writer = app.createWriter(writer_path)
        require(writer is not None, "create a Write")
        writer.setPosition(x + 150, y + 320)
        require(writer.connectInput(0, render), "connect the Write to the USDRender")

        def options(p):
            return [str(o) for o in p.getOptions()]

        def choose(p, wanted):
            ids = [o.lower() for o in options(p)]
            if wanted.lower() in ids:
                p.set(ids.index(wanted.lower()))
                return True
            return False

        app.addFormat("m895storm %dx%d" % RENDER_SIZE)
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = options(fmt)
            index = next((i for i, o in enumerate(ids) if "m895storm" in o), None)
            if index is not None:
                fmt.setValue(index)
        param(settings, "NatronParamFormatSize").set(RENDER_SIZE[0], RENDER_SIZE[1])
        camera = param(settings, "camera")
        ok = yield ("until", lambda: "/World/Cam" in options(camera), POLL_TIMEOUT_S)
        check(ok and choose(camera, "/World/Cam"), "the settings' Camera menu lists /World/Cam (%r)" % (options(camera),))
        renderer = param(settings, "defaultRenderer")
        require(choose(renderer, STORM_ID), "Storm is listed by the Default Renderer menu (%r)" % (options(renderer),))

        def render_to(name):
            if os.path.exists(writer_path):
                os.remove(writer_path)
            param(writer, "filename").setValue(writer_path)
            app.renderBlocking(writer, LAST_FRAME, LAST_FRAME)
            if not os.path.isfile(writer_path):
                for node in (render, settings, fire["USDAssignMaterial"], fire["USDVolumeMaterial"], writer):
                    message = node.getPersistentMessage() or ""
                    if message:
                        report("NOTE %s: %s" % (node.getScriptName(), message))
                return None
            image = QImage(writer_path)
            if image.isNull():
                return None
            kept = os.path.join(OUT, "m895_pyro_toolsets_fire_storm_%s.png" % name)
            image.save(kept)
            report("SHOT " + kept)
            return image.convertToFormat(QImage.Format_ARGB32)

        material = fire["USDVolumeMaterial"]
        looks = {}
        for name in ("emissionMode", "emissionStrength", "secondEmissionStrength"):
            looks[name] = param(material, name).getValue()
        param(material, "emissionMode").setValue(EMISSION_GRID)
        param(material, "emissionStrength").setValue(0.0)
        param(material, "secondEmissionStrength").setValue(0.0)
        yield ("sleep", SETTLE_MS)
        dark = render_to("dark")
        for name, value in looks.items():
            param(material, name).setValue(value)
        yield ("sleep", SETTLE_MS)
        lit_image = render_to("lit")
        require(dark is not None and lit_image is not None, "the Fire's Storm renders wrote images")
        require(dark.size() == lit_image.size(), "the two renders have one size")

        def channels(c):
            return ((c >> 16) & 255, (c >> 8) & 255, c & 255, (c >> 24) & 255)

        w, h = dark.width(), dark.height()
        covered = bytearray(w * h)
        for yy in range(h):
            for xx in range(w):
                if (dark.pixel(xx, yy) >> 24) & 255:
                    for ny in range(max(0, yy - MARGIN), min(h, yy + MARGIN + 1)):
                        lo, hi = max(0, xx - MARGIN), min(w, xx + MARGIN + 1)
                        covered[ny * w + lo:ny * w + hi] = b"\x01" * (hi - lo)
        footprint = 0
        lit = 0
        outside = 0
        for yy in range(0, h, 2):
            for xx in range(0, w, 2):
                inside = bool(covered[yy * w + xx])
                footprint += 1 if inside else 0
                r, g, b, _ = channels(lit_image.pixel(xx, yy))
                br, bg, bb, _ = channels(dark.pixel(xx, yy))
                if (r + g + b) - (br + bg + bb) <= LIT_SUM:
                    continue
                lit += 1
                if not inside:
                    outside += 1
        report("NOTE Fire Storm render: %d lit of a %d-pixel footprint, %d lit outside it" % (lit, footprint, outside))
        check(footprint > 0, "the Fire's volume covers pixels in the Storm render")
        check(lit > 0, "the Fire's Storm render gives off light")
        check(outside == 0, "no pixel outside the Fire's volume is lit (%d)" % outside)
        check(lit < MAX_LIT_SHARE * footprint,
              "the Fire glows only where it burns or is hot: %d lit of %d footprint pixels, wanted under %.0f%%"
              % (lit, footprint, 100 * MAX_LIT_SHARE))
        for node in (writer, render, settings, merge, read):
            node.destroy()

    # ---- Cache on a solver inside a Group

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui":
                return w
        return None

    def graph_of(group=None):
        """The NodeGraph of group, or the root graph when None: a group's graph is named after its label."""
        label = group.getLabel() if group is not None else ""
        found = [g for g in widgets_of("NodeGraph") if g.objectName() == label]
        return hold(found[-1]) if found else None

    def show_graph_tab(label):
        for i in range(1, MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    pane.setCurrentIndex(t)
                    QApplication.processEvents()
                    return True
        return False

    def focus_graph(group=None):
        """Makes group's graph (the root graph when None) the active one, as clicking into it does:
        a toolset acts on the selection of the active graph."""
        require(show_graph_tab(group.getLabel() if group is not None else ROOT_GRAPH_TAB),
                "the %s graph has a tab" % (group.getLabel() if group is not None else "root"))
        win = main_window()
        require(win is not None, "the main window exists")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), ACTIVATE_TIMEOUT_S)
        require(ok, "the main window is active", "an inactive window drops the graph's focus")
        graph = graph_of(group)
        require(graph is not None and graph.isVisible(), "the %s graph is shown"
                % (group.getLabel() if group is not None else "root"))
        graph.setFocus(Qt.OtherFocusReason)
        QApplication.processEvents()

    def open_group_graph(group):
        """Dives into group from the root graph with a Shift+double-click, as a user does: a group
        created while no graph has had focus gets its graph without a tab."""
        if show_graph_tab(group.getLabel()):
            return
        yield from focus_graph()
        root = graph_of()
        # The dive-in appends the tab to the pane of the last focused graph.
        QApplication.sendEvent(root, QFocusEvent(QEvent.FocusIn, Qt.OtherFocusReason))
        x, y = group.getPosition()[0:2]
        w, h = group.getSize()[0:2]
        centre = QPointF(x + w / 2.0, y + h / 2.0)
        root.centerOn(centre)
        QApplication.processEvents()
        pos = QPointF(root.mapFromScene(centre))
        QApplication.sendEvent(root.viewport(),
                               QMouseEvent(QEvent.MouseButtonDblClick, pos, Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier))
        QApplication.processEvents()
        gt.close_all_panels()
        require(show_graph_tab(group.getLabel()), "a Shift+double-click on %s in the root graph opens its graph in a tab"
                % group.getLabel())

    def group_names(group):
        return set(n.getScriptName() for n in group.getChildren())

    def cache_in_group():
        group = app.createNode("Group")
        require(group is not None, "create a Group")
        group.setPosition(1400, 0)
        yield ("sleep", SETTLE_MS)
        inner_solver = app.createNode(SOLVER_ID, -1, group)
        require(inner_solver is not None, "create a PyroSolver inside %s" % group.getLabel(), plugin_problem(SOLVER_ID))
        inner_solver.setPosition(0, 0)
        require(inner_solver.setScriptName(SHARED_SOLVER_NAME), "the PyroSolver inside %s takes the name %s"
                % (group.getLabel(), SHARED_SOLVER_NAME))
        inner_reader = app.createNode("GeoFileCache", -1, group)
        require(inner_reader is not None, "create a GeoFileCache inside %s" % group.getLabel())
        inner_reader.setPosition(0, 200)
        require(inner_reader.connectInput(0, inner_solver), "the GeoFileCache inside %s reads its PyroSolver"
                % group.getLabel())
        container = inner_solver.getContainerGroup()
        check(container is not None and name_of(container) == name_of(group),
              "getContainerGroup() of a node inside %s is %s (got %r)" % (group.getLabel(), group.getLabel(), name_of(container)))
        check(group.getContainerGroup() is None, "getContainerGroup() of a root node is None")

        # A root solver under the same script name, read at the root, which Cache must leave alone.
        root_solver = make(SOLVER_ID, 1400, 400)
        require(root_solver.setScriptName(SHARED_SOLVER_NAME), "a root PyroSolver takes the name %s" % SHARED_SOLVER_NAME)
        root_reader = make("GeoFileCache", 1400, 600)
        require(root_reader.connectInput(0, root_solver), "the root GeoFileCache reads the root PyroSolver")

        yield from open_group_graph(group)
        yield from focus_graph(group)
        gui_app.clearSelection(group)
        gui_app.selectNode(inner_solver, True)
        QApplication.processEvents()
        selected = [name_of(n) for n in gui_app.getSelectedNodes()]
        require(selected == [name_of(inner_solver)], "the active graph's selection is %s's PyroSolver (got %r)"
                % (group.getLabel(), selected))

        root_before = node_names()
        group_before = group_names(group)
        del toolset_errors[:]
        gui_app.createNodeInGraph(TOOLSETS["cache"][0])
        check(not toolset_errors, "the Cache toolset builds inside %s without raising%s"
              % (group.getLabel(), (": " + toolset_errors[-1]) if toolset_errors else ""))
        gt.close_all_panels()
        made = sorted(group_names(group) - group_before)
        check(node_names() == root_before, "Cache inside %s creates nothing at the root (got %r)"
              % (group.getLabel(), sorted(node_names() - root_before)))
        check(len(made) == 1, "Cache inside %s creates one node there (got %r)" % (group.getLabel(), made))
        if len(made) == 1:
            new_cache = group.getNode(made[0])
            require(new_cache is not None, "%s holds %s" % (group.getLabel(), made[0]))
            check(new_cache.getPluginID() == "GeoFileCache", "Cache inside %s creates a GeoFileCache (got %s)"
                  % (group.getLabel(), new_cache.getPluginID()))
            check(input_name(new_cache, 0) == name_of(inner_solver), "the new GeoFileCache reads the solver inside %s"
                  % group.getLabel())
            check(input_name(inner_reader, 0) == name_of(new_cache),
                  "what read the solver inside %s reads the new GeoFileCache" % group.getLabel())
            check(input_name(root_reader, 0) == name_of(root_solver), "the root GeoFileCache still reads the root PyroSolver")
            cache_file = param(new_cache, "filename").getValue()
            root_file = "[Project]/geo/%s.v$VER3.$F4.ngeo" % new_cache.getScriptName()
            wanted = "[Project]/geo/%s.%s.v$VER3.$F4.ngeo" % (group.getScriptName(), new_cache.getScriptName())
            check(cache_file == wanted and cache_file != root_file,
                  "the GeoFileCache inside %s writes %s, apart from a root cache named %s (got %r)"
                  % (group.getLabel(), wanted, new_cache.getScriptName(), cache_file))

            label = TOOLSETS["cache"][1]
            text = undo_text()
            check(label in text, "the Edit menu's Undo names %s inside %s (got %r)" % (label, group.getLabel(), text))
            a = undo_action()
            require(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu")
            a.trigger()
            QApplication.processEvents()
            ok = yield ("until", lambda: made[0] not in group_names(group), POLL_TIMEOUT_S)
            check(ok, "one undo removes the GeoFileCache Cache made inside %s" % group.getLabel())
            check(input_name(inner_reader, 0) == name_of(inner_solver),
                  "undoing Cache inside %s reconnects the GeoFileCache to the solver" % group.getLabel())

        gui_app.clearSelection(group)
        gui_app.selectNode(inner_solver, True)
        QApplication.processEvents()
        root_before = node_names()
        group_before = group_names(group)
        del toolset_errors[:]
        gui_app.createNodeInGraph(TOOLSETS["collision"][0])
        check(not toolset_errors, "the Collision toolset builds inside %s without raising%s"
              % (group.getLabel(), (": " + toolset_errors[-1]) if toolset_errors else ""))
        gt.close_all_panels()
        collision_made = sorted(group_names(group) - group_before)
        check(node_names() == root_before, "Collision inside %s creates nothing at the root (got %r)"
              % (group.getLabel(), sorted(node_names() - root_before)))
        collision_plugins = sorted(group.getNode(n).getPluginID() for n in collision_made if group.getNode(n) is not None)
        check(collision_plugins == ["GeoPrimitive", "GeoTransform", "VDBFromPolygons"],
              "Collision inside %s builds a cube, a GeoTransform and a VDBFromPolygons there (got %r)"
              % (group.getLabel(), collision_plugins))
        collider = inner_solver.getInput(COLLISION_INPUT)
        check(collider is not None and collider.getPluginID() == "VDBFromPolygons" and name_of(collider) in collision_made,
              "the solver inside %s collides with the VDBFromPolygons built there (got %r)"
              % (group.getLabel(), name_of(collider)))
        check(root_solver.getInput(COLLISION_INPUT) is None, "Collision inside %s leaves the root PyroSolver alone"
              % group.getLabel())
        if collision_made:
            label = TOOLSETS["collision"][1]
            text = undo_text()
            check(label in text, "the Edit menu's Undo names %s inside %s (got %r)" % (label, group.getLabel(), text))
            a = undo_action()
            require(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu")
            a.trigger()
            QApplication.processEvents()
            ok = yield ("until", lambda: not (set(collision_made) & group_names(group)), POLL_TIMEOUT_S)
            check(ok, "one undo removes the Collision network made inside %s" % group.getLabel())
            check(inner_solver.getInput(COLLISION_INPUT) is None,
                  "undoing Collision inside %s empties the solver's Collision input" % group.getLabel())
        gui_app.clearSelection(group)
        yield from focus_graph()
        for node in (root_reader, root_solver, group):
            node.destroy()

    # ---- the run

    def steps():
        section("smoke")
        smoke_made = run_toolset("smoke")
        smoke = check_plume("smoke", smoke_made)
        add_probe("smoke", smoke)
        low = centroid_y((yield from stats_at("smoke", smoke, 1)), "smoke", 1)
        high = centroid_y((yield from stats_at("smoke", smoke, LAST_FRAME)), "smoke", LAST_FRAME)
        check(high > low + MIN_RISE, "the Smoke's density centroid rises by frame %d: y %.3f -> %.3f, wanted over +%.2f"
              % (LAST_FRAME, low, high, MIN_RISE))
        yield from view_node(smoke["USDAssignMaterial"])
        yield from screenshot("smoke")

        section("fire")
        fire_made = run_toolset("fire")
        fire = check_plume("fire", fire_made)
        add_probe("fire", fire)
        fire_early = (yield from stats_at("fire", fire, 1))
        fire_mid = (yield from stats_at("fire", fire, EARLY_FRAME))
        fire_last = (yield from stats_at("fire", fire, LAST_FRAME))
        fire_density = grid(fire_last, "density", "fire", LAST_FRAME)
        check(fire_density[0] > 0.0, "the Fire holds density at frame %d (largest %.4f)" % (LAST_FRAME, fire_density[0]))
        grid(fire_last, "flame", "fire", LAST_FRAME)
        yield from storm_render(fire)
        yield from view_node(fire["USDAssignMaterial"])
        yield from screenshot("fire")

        section("explosion")
        explosion_made = run_toolset("explosion")
        explosion = check_plume("explosion", explosion_made)
        activation = param(explosion["PyroSolver"], "source1Activation")
        check(activation.getValueAtTime(BURST_FRAME) and not activation.getValueAtTime(BURST_FRAME + 1),
              "the Explosion's source is active up to frame %d only" % BURST_FRAME)
        add_probe("explosion", explosion)
        blast_early = (yield from stats_at("explosion", explosion, 1))
        blast_burst = (yield from stats_at("explosion", explosion, BURST_FRAME))
        blast_mid = (yield from stats_at("explosion", explosion, EARLY_FRAME))
        blast_last = (yield from stats_at("explosion", explosion, LAST_FRAME))
        fire_growth = grid(fire_mid, "rh", "fire", EARLY_FRAME)[0] - grid(fire_early, "rh", "fire", 1)[0]
        blast_growth = grid(blast_mid, "rh", "explosion", EARLY_FRAME)[0] - grid(blast_early, "rh", "explosion", 1)[0]
        check(blast_growth > fire_growth,
              "the Explosion's bounds grow faster than the Fire's over frames 1 to %d: radius +%.3f against +%.3f"
              % (EARLY_FRAME, blast_growth, fire_growth))
        blast_density = grid(blast_last, "density", "explosion", LAST_FRAME)
        check(blast_density[1] > fire_density[1],
              "the Explosion holds more density than the Fire at frame %d: sum %.3f against %.3f (largest %.3f against %.3f)"
              % (LAST_FRAME, blast_density[1], fire_density[1], blast_density[0], fire_density[0]))
        hot = grid(blast_burst, "temperature", "explosion", BURST_FRAME)[0]
        cooled = grid(blast_last, "temperature", "explosion", LAST_FRAME)[0]
        check(0.0 < cooled < COOLED_SHARE * hot,
              "the Explosion cools after its burst: largest temperature %.3f at frame %d, %.3f at frame %d"
              % (hot, BURST_FRAME, cooled, LAST_FRAME))
        yield from view_node(explosion["USDAssignMaterial"])
        yield from screenshot("explosion")

        section("color smoke")
        color_made = run_toolset("color_smoke")
        color = check_plume("color_smoke", color_made)
        exported = [param(color["PyroSolver"], "exportField%dField" % i).getValue()
                    for i in range(1, param(color["PyroSolver"], "fieldsToExport").getValue() + 1)]
        check("Cd" in exported, "the Color Smoke exports Cd (%r)" % exported)
        check(param(color["PyroSource"], "attributes").getValue() == 3, "the Color Smoke's PyroSource adds a Cd row")
        yield from view_node(color["USDAssignMaterial"])
        yield from screenshot("color_smoke")

        section("collision and cache with no solver selected")
        for key in ("collision", "cache"):
            label = TOOLSETS[key][1]
            before = undo_text()
            made = run_toolset(key)
            check(not made, "%s with no PyroSolver selected creates nothing (got %r)" % (label, names_of(made)))
            check(undo_text() == before, "%s with no PyroSolver selected leaves the undo history (%r, was %r)"
                  % (label, undo_text(), before))
            ok = yield ("until", lambda: label in nc.titles(), NOTIFY_TIMEOUT_S)
            check(ok, "%s with no PyroSolver selected posts a notification (%r)" % (label, nc.titles()))

        section("collision")
        solver = smoke["PyroSolver"]
        collision_made = run_toolset("collision", solver)
        sdf = only(collision_made, "VDBFromPolygons", "Collision")
        check(sorted(collision_made) == ["GeoPrimitive", "GeoTransform", "VDBFromPolygons"],
              "Collision builds a cube, a GeoTransform and a VDBFromPolygons (got %r)" % sorted(collision_made))
        check(input_name(solver, COLLISION_INPUT) == name_of(sdf), "the VDBFromPolygons feeds the Smoke's Collision input")
        yield from view_node(smoke["USDAssignMaterial"])
        yield from screenshot("collision")

        section("cache")
        old_cache = smoke["GeoFileCache"]
        cache_made = run_toolset("cache", solver)
        check(sorted(cache_made) == ["GeoFileCache"], "Cache builds one GeoFileCache (got %r)" % sorted(cache_made))
        new_cache = only(cache_made, "GeoFileCache", "Cache")
        check(input_name(new_cache, 0) == name_of(solver), "the new GeoFileCache reads the Smoke's solver")
        check(input_name(old_cache, 0) == name_of(new_cache), "what read the solver reads the new GeoFileCache")
        # The cache passes its input through, so the frame shown is unchanged and the view has no
        # reason to sync again.
        yield from screenshot("cache")

        section("smoke from a selected node, run again")
        cube = make("GeoPrimitive", 900, 0)
        param(cube, "type").setValue(SHAPE_CUBE)
        again_made = run_toolset("smoke", cube)
        again = check_plume("smoke", again_made, emitter_id=None)
        check(input_name(again["PyroSource"], 0) == name_of(cube), "the second Smoke emits from the selected cube")
        first_names = set(names_of(smoke_made))
        check(not (set(names_of(again_made)) & first_names), "the second Smoke's nodes have names of their own")

        section("collision on a connected input")
        again_solver = again["PyroSolver"]
        held = make("GeoPrimitive", 1100, 0)
        require(again_solver.connectInput(COLLISION_INPUT, held), "a GeoPrimitive feeds the second Smoke's Collision input")
        wrap_made = run_toolset("collision", again_solver)
        check(sorted(wrap_made) == ["VDBFromPolygons"],
              "Collision on a connected input builds only a VDBFromPolygons (got %r)" % sorted(wrap_made))
        wrap = only(wrap_made, "VDBFromPolygons", "Collision")
        check(input_name(wrap, 0) == name_of(held), "the VDBFromPolygons converts the GeoPrimitive the input had")
        check(input_name(again_solver, COLLISION_INPUT) == name_of(wrap),
              "the VDBFromPolygons feeds the second Smoke's Collision input")
        before = undo_text()
        repeat_made = run_toolset("collision", again_solver)
        check(not repeat_made, "Collision on a solver that already collides creates nothing (got %r)" % names_of(repeat_made))
        check(input_name(again_solver, COLLISION_INPUT) == name_of(wrap), "Collision leaves an existing collider in place")
        check(undo_text() == before, "Collision on a solver that already collides leaves the undo history (%r, was %r)"
              % (undo_text(), before))

        section("undo")
        yield from undo_network("collision", names_of(wrap_made))
        check(input_name(again_solver, COLLISION_INPUT) == name_of(held),
              "undoing Collision reconnects the GeoPrimitive to the Collision input")
        yield from undo_network("smoke", names_of(again_made))
        check(app.getNode(name_of(cube)) is not None, "undoing the second Smoke keeps the selected cube")
        yield from undo_network("cache", names_of(cache_made))
        check(input_name(old_cache, 0) == name_of(solver), "undoing Cache reconnects the GeoFileCache to the solver")
        yield from undo_network("collision", names_of(collision_made))
        check(solver.getInput(COLLISION_INPUT) is None, "undoing Collision empties the Collision input")
        for key, made in (("color_smoke", color_made), ("explosion", explosion_made), ("fire", fire_made),
                          ("smoke", smoke_made)):
            yield from undo_network(key, names_of(made))

        section("cache inside a group")
        yield from cache_in_group()
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
