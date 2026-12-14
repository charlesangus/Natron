"""An explosion built by the PyroSolver's Quick Setups, cached, and rendered through Storm.

Graph: a PyroSolver on an empty graph; its Quick Setups "Initialize Explosion" builds a GeoPrimitive sphere emitter into a PyroSource into a
VolumeRasterizeAttributes feeding the solver and sets its flame, expansion and emit-from-flame knobs, then
"Create Render Stage" builds PyroBakeVolume -> GeoToUSD -> USDMerge (two USDLights and a USDCamera) -> USDRender, and
"Cache Simulation" adds a GeoFileCache after the solver. The solver runs on the CPU at a coarse Voxel Size (SOLVER_VOXEL_SIZE)
so 48 frames stay inside the time budget.

Sections:
  - quick setups: the expected nodes exist and are connected, and the solver's knobs hold the explosion values;
  - interactive: the solver output at CHECK_FRAME is written to a .vdb through a VDBWrite on the solver, and its density
    holds voxels (counted from the file header's metadata);
  - cache: the GeoFileCache renders frames 1 to LAST_FRAME to .ngeo files under the output directory;
  - cached: in Load From Disk mode a second VDBWrite writes the same frame from the cache, and the two .vdb files match
    (see below);
  - render: with the camera where Create Render Stage placed it, USDRender in Storm writes a PNG of CHECK_FRAME whose centre
    differs from the background, and the Viewer shows it.

The Python bindings expose no geometry hash, so the cached and interactive frames are compared as the .vdb files VDBWrite
writes from each: equal size, and at most MAX_DIFFERING_BYTES differing bytes (an OpenVDB file header carries a per-file uuid).
Renders: m548_pyro_explosion_f24.png (the Storm render) and m548_pyro_explosion_viewer_f24.png (the screen) in $NATRON_GUI_TEST_OUT.
Solving 48 frames on the CPU is slow: run with GUI_TEST_TIMEOUT above its 300 s default.

Usage: GUI_TEST_TIMEOUT=1500 Tests/gui/run-gui-test.sh Tests/gui/m548_pyro_explosion.py
"""
import os
import re
import shutil
import struct
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 1500
STARTUP_TIMEOUT_S = 60.0
VIEWER_TIMEOUT_S = 120.0
SETTLE_MS = 700
LAST_FRAME = 48
CHECK_FRAME = 24
SOLVER_VOXEL_SIZE = 0.2
USE_GPU_OFF = 2
CACHE_MODE_LOAD = 1
FRAME_RANGE_MANUAL = 2
FORMAT_W = 480
FORMAT_H = 270
STORM_ID = "HdStormRendererPlugin"
MAX_DIFFERING_BYTES = 64
RENDER_TIMEOUT_S = 240.0
# A centre pixel is part of the picture when its channel sum differs from the mean corner's by more than DIFF_SUM.
DIFF_SUM = 40
MIN_PICTURE_FRACTION = 0.002

try:
    import faulthandler

    from PySide6.QtGui import QImage

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, section, shot, viewer_up

    _watchdog_file = open(os.path.join(OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    work_dir = os.path.join(OUT, "m548-work")
    cache_dir = os.path.join(work_dir, "cache")
    vdb_dir = os.path.join(work_dir, "vdb")
    for d in (cache_dir, vdb_dir):
        if os.path.isdir(d):
            shutil.rmtree(d)
        os.makedirs(d)

    _held = []

    def hold(x):
        """Keeps a wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if x is not None and not any(x is h for h in _held):
            _held.append(x)
        return x

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return hold(node)

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return hold(p)

    def nodes_of(plugin_id):
        return [hold(n) for n in app.getChildren() if n.getPluginID() == plugin_id]

    def input_of(node, index):
        try:
            return node.getInput(index)
        except Exception:
            return None

    def inputs_of(node, count=6):
        return [s for s in (input_of(node, i) for i in range(count)) if s is not None]

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def option_index(knob, wanted_id):
        """getOptions() returns the option ids, not the labels the menu shows."""
        for i, option in enumerate(knob.getOptions()):
            if str(option) == wanted_id:
                return i
        return None

    def run_quick_setup(knob, option_id):
        index = option_index(knob, option_id)
        require(index is not None, "Quick Setups lists %r (%r)" % (option_id, [str(o) for o in knob.getOptions()]))
        knob.setValue(index)
        check(knob.getValue() == 0, "Quick Setups returns to None after %r" % option_id)

    def vdb_voxel_counts(path):
        """Each grid's file_voxel_count, in file order, read from the metadata OpenVDB writes in the file header.

        A metadata entry is the name, then a length-prefixed type name and a length-prefixed value. A grid's entries
        are written in name order, so its "name" entry follows its count.
        """
        with open(path, "rb") as f:
            data = f.read()

        def entry(after):
            type_len = struct.unpack_from("<I", data, after)[0]
            kind = data[after + 4:after + 4 + type_len]
            at = after + 4 + type_len
            value_len = struct.unpack_from("<I", data, at)[0]
            return kind, data[at + 4:at + 4 + value_len]

        events = []
        for key in (b"name", b"file_voxel_count"):
            for m in re.finditer(re.escape(struct.pack("<I", len(key)) + key), data):
                kind, value = entry(m.end())
                if key == b"name" and kind == b"string":
                    events.append((m.start(), "name", value.decode("utf-8", "replace")))
                elif key == b"file_voxel_count" and kind == b"int64":
                    events.append((m.start(), "count", struct.unpack("<q", value)[0]))
        counts = {}
        pending = None
        for _, what, value in sorted(events):
            if what == "count":
                pending = value
            elif pending is not None:
                counts[value] = pending
                pending = None
        return counts

    def write_vdb(node, path, label):
        """Renders CHECK_FRAME through the VDBWrite and waits until path exists with a stable size.

        The 'Rendering finished' log line is also printed when a render fails or aborts, so the file, not the
        return of renderBlocking, is what proves the write; on a miss the node's message and the folder are reported.
        """
        if os.path.exists(path):
            os.remove(path)
        app.render(node, CHECK_FRAME, CHECK_FRAME)
        state = {"size": -1}

        def stable():
            if not os.path.exists(path):
                return False
            size = os.path.getsize(path)
            same = size > 0 and size == state["size"]
            state["size"] = size
            return same

        ok = yield ("until", stable, RENDER_TIMEOUT_S)
        if not ok:
            folder = os.path.dirname(path)
            report("NOTE %s VDBWrite message %r, PyroSolver message %r, directory %r"
                   % (label, node.getPersistentMessage(), solver.getPersistentMessage(),
                      sorted(os.listdir(folder)) if os.path.isdir(folder) else None))
        return ok

    app.getProjectParam("frameRange").set(1, LAST_FRAME)
    app.addFormat("m548Explosion %dx%d" % (FORMAT_W, FORMAT_H))
    project_format = app.getProjectParam("outputFormat")
    format_options = [str(o) for o in project_format.getOptions()]
    project_format.setValue(next((i for i, o in enumerate(format_options) if "m548Explosion" in o), len(format_options) - 1))

    check(len(app.getChildren()) <= 1, "the graph starts empty (%d nodes)" % len(app.getChildren()))
    solver = make("PyroSolver", 0, 0)
    param(solver, "voxelSize").setValue(SOLVER_VOXEL_SIZE)
    param(solver, "useGpu").setValue(USE_GPU_OFF)
    quick = param(solver, "quickSetups")

    run_quick_setup(quick, "initializeExplosion")
    run_quick_setup(quick, "createRenderStage")

    sources = nodes_of("PyroSource")
    rasterizers = nodes_of("VolumeRasterizeAttributes")
    emitters = nodes_of("GeoPrimitive")
    bakes = nodes_of("PyroBakeVolume")
    to_usds = nodes_of("GeoToUSD")
    lights = nodes_of("USDLight")
    cameras = nodes_of("USDCamera")
    merges = nodes_of("USDMerge")
    renders = nodes_of("USDRender")

    def steps():
        section("quick setups")
        for name, found, count in (("PyroSource", sources, 1), ("VolumeRasterizeAttributes", rasterizers, 1),
                                   ("GeoPrimitive", emitters, 1),
                                   ("PyroBakeVolume", bakes, 1), ("GeoToUSD", to_usds, 1), ("USDLight", lights, 2),
                                   ("USDCamera", cameras, 1), ("USDMerge", merges, 1), ("USDRender", renders, 1)):
            require(len(found) == count, "Initialize Explosion and Create Render Stage made %d %s (%d)" % (count, name, len(found)))
        source, rasterize, bake, to_usd, camera, merge, render = (sources[0], rasterizers[0], bakes[0], to_usds[0],
                                                                   cameras[0], merges[0], renders[0])
        check(same(input_of(source, 0), emitters[0]), "the GeoPrimitive emitter feeds the PyroSource")
        check(same(input_of(rasterize, 0), source), "the PyroSource feeds the VolumeRasterizeAttributes")
        check(same(input_of(solver, 0), rasterize), "the VolumeRasterizeAttributes feeds the PyroSolver")
        check(same(input_of(bake, 0), solver), "the PyroSolver feeds the PyroBakeVolume")
        check(same(input_of(to_usd, 0), bake), "the PyroBakeVolume feeds the GeoToUSD")
        merge_inputs = [s.getScriptName() for s in inputs_of(merge)]
        for label, node in (("GeoToUSD", to_usd), ("USDCamera", camera), ("first USDLight", lights[0]), ("second USDLight", lights[1])):
            check(node.getScriptName() in merge_inputs, "the %s feeds the USDMerge (%r)" % (label, merge_inputs))
        check(same(input_of(render, 0), merge), "the USDMerge feeds the USDRender")
        light_types = sorted(str(param(l, "lightType").getValue()) for l in lights)
        check(len(set(light_types)) == 2, "the two USDLights have different types (%r)" % (light_types,))
        for knob in ("createFlameField", "addExpansion", "emitTemperatureFromFlame", "emitDensityFromFlame"):
            check(bool(param(solver, knob).getValue()), "Initialize Explosion turns %s on" % knob)
        check(param(solver, "numberOfSources").getValue() == 2, "Initialize Explosion lists two source volumes (flame and temperature)")
        check(abs(param(rasterize, "voxelSize").getValue() - SOLVER_VOXEL_SIZE) < 1e-6,
              "the VolumeRasterizeAttributes takes the solver's Voxel Size")
        rasterized = str(param(rasterize, "attributes").getValue()).split()
        check("flame" in rasterized and "temperature" in rasterized,
              "the VolumeRasterizeAttributes splats the flame and temperature it sources (%r)" % (rasterized,))
        emitter_radius = param(emitters[0], "sphereRadius").getValue()
        report("NOTE emitter radius %.3f at Voxel Size %.3f" % (emitter_radius, SOLVER_VOXEL_SIZE))

        section("interactive")
        live = make("VDBWrite", 300, 100)
        require(live.connectInput(0, solver), "connect the PyroSolver into the live VDBWrite")
        live_path = os.path.join(vdb_dir, "live.####.vdb")
        param(live, "filename").setValue(live_path)
        param(live, "frameRange").setValue(FRAME_RANGE_MANUAL)
        param(live, "firstFrame").setValue(CHECK_FRAME)
        param(live, "lastFrame").setValue(CHECK_FRAME)
        live_file = os.path.join(vdb_dir, "live.%04d.vdb" % CHECK_FRAME)
        live_ok = yield from write_vdb(live, live_file, "interactive")
        require(live_ok and os.path.isfile(live_file) and os.path.getsize(live_file) > 0,
                "the interactive solver output at frame %d is written (%s)" % (CHECK_FRAME, live_file))
        counts = vdb_voxel_counts(live_file)
        report("NOTE frame %d voxel counts %r; PyroSolver message %r, VolumeRasterizeAttributes message %r"
               % (CHECK_FRAME, counts, solver.getPersistentMessage(), rasterize.getPersistentMessage()))
        check(counts.get("density", 0) > 0, "the solver's density at frame %d holds voxels (%r)" % (CHECK_FRAME, counts.get("density")))
        yield ("sleep", 100)

        section("cache")
        run_quick_setup(quick, "cacheSimulation")
        caches = nodes_of("GeoFileCache")
        require(len(caches) == 1, "Cache Simulation made one GeoFileCache (%d)" % len(caches))
        cache = caches[0]
        check(same(input_of(cache, 0), solver), "the PyroSolver feeds the GeoFileCache")
        check(bool(param(solver, "cacheSimulation").getValue()), "Cache Simulation turns the solver's Cache Simulation on")
        param(cache, "filename").setValue(os.path.join(cache_dir, "explosion.####.ngeo"))
        app.renderBlocking(cache, 1, LAST_FRAME)
        written = sorted(f for f in os.listdir(cache_dir) if f.endswith(".ngeo"))
        report("NOTE cache files: %d" % len(written))
        check(len(written) == LAST_FRAME, "the cache wrote %d .ngeo files (%d)" % (LAST_FRAME, len(written)))
        check(all(os.path.getsize(os.path.join(cache_dir, f)) > 0 for f in written), "every cache file is non-empty")
        yield ("sleep", 100)

        section("cached")
        param(cache, "mode").setValue(CACHE_MODE_LOAD)
        cached = make("VDBWrite", 300, 200)
        require(cached.connectInput(0, cache), "connect the GeoFileCache into the cached VDBWrite")
        param(cached, "filename").setValue(os.path.join(vdb_dir, "cached.####.vdb"))
        param(cached, "frameRange").setValue(FRAME_RANGE_MANUAL)
        param(cached, "firstFrame").setValue(CHECK_FRAME)
        param(cached, "lastFrame").setValue(CHECK_FRAME)
        cached_file = os.path.join(vdb_dir, "cached.%04d.vdb" % CHECK_FRAME)
        cached_ok = yield from write_vdb(cached, cached_file, "cached")
        require(cached_ok and os.path.isfile(cached_file), "the cached frame %d is written (%s)" % (CHECK_FRAME, cached_file))
        with open(live_file, "rb") as f:
            live_bytes = f.read()
        with open(cached_file, "rb") as f:
            cached_bytes = f.read()
        check(len(live_bytes) == len(cached_bytes), "the cached and interactive frame %d files have the same size (%d, %d)"
              % (CHECK_FRAME, len(cached_bytes), len(live_bytes)))
        if len(live_bytes) == len(cached_bytes):
            differing = sum(1 for a, b in zip(live_bytes, cached_bytes) if a != b)
            report("NOTE cached vs interactive frame %d: %d differing bytes of %d" % (CHECK_FRAME, differing, len(live_bytes)))
            check(differing <= MAX_DIFFERING_BYTES, "the cached frame %d matches the interactive one (%d differing bytes, wanted <= %d)"
                  % (CHECK_FRAME, differing, MAX_DIFFERING_BYTES))
        param(cache, "mode").setValue(0)

        section("render")
        camera_at = [param(camera, "translate").getValue(d) for d in range(3)]
        report("NOTE Create Render Stage camera at %r" % (camera_at,))
        check(camera_at[2] > 0.0, "Create Render Stage backs the camera along +Z to frame the solver (%r)" % (camera_at,))
        renderer = param(render, "renderer")
        index = option_index(renderer, STORM_ID)
        require(index is not None, "USDRender lists Storm (%r)" % [str(o) for o in renderer.getOptions()])
        renderer.setValue(index)
        png = os.path.join(work_dir, "explosion.png")
        write = app.createWriter(png)
        require(write is not None, "create a Write")
        hold(write)
        write.setPosition(0, 600)
        require(write.connectInput(0, render), "connect the Write to the USDRender")
        app.renderBlocking(write, CHECK_FRAME, CHECK_FRAME)
        require(os.path.isfile(png), "Storm rendered frame %d to a PNG" % CHECK_FRAME)
        image = QImage(png)
        require(not image.isNull(), "the render is a readable image")
        image = image.convertToFormat(QImage.Format_RGB32)
        kept = os.path.join(OUT, "m548_pyro_explosion_f%d.png" % CHECK_FRAME)
        image.save(kept)
        report("SHOT " + kept)

        def channel_sum(x, y):
            c = image.pixel(x, y)
            return ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255)

        w, h = image.width(), image.height()
        background = sum(channel_sum(x, y) for x, y in ((2, 2), (w - 3, 2), (2, h - 3), (w - 3, h - 3))) / 4.0
        centre = [channel_sum(x, y) for y in range(h // 4, 3 * h // 4) for x in range(w // 4, 3 * w // 4)]
        picture = [s for s in centre if abs(s - background) > DIFF_SUM]
        fraction = len(picture) / float(len(centre))
        report("NOTE render %dx%d, background sum %.1f, centre fraction off background %.4f" % (w, h, background, fraction))
        check(fraction > MIN_PICTURE_FRACTION, "the Storm render's centre has non-background pixels (%.4f of them, wanted > %.4f)"
              % (fraction, MIN_PICTURE_FRACTION))

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        hold(viewer)
        viewer.setPosition(0, 700)
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        py_viewer = hold(app.getViewer(viewer.getScriptName()))
        require(py_viewer is not None, "the viewer has a Python handle")
        ok = yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        check(ok, "the viewer is up")
        py_viewer.seek(CHECK_FRAME)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: app.timelineGetTime() == CHECK_FRAME, VIEWER_TIMEOUT_S)
        check(ok, "the timeline is at frame %d" % CHECK_FRAME)
        yield ("sleep", 3000)
        shot("m548_pyro_explosion_viewer_f%d.png" % CHECK_FRAME)
        faulthandler.cancel_dump_traceback_later()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
