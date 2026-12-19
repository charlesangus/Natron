"""A smoke plume in the GUI: GeoPrimitive sphere -> VDBFromPolygons (fog) -> PyroSolver -> GeoToUSD -> Viewer1.

Graph: a sphere of radius SPHERE_RADIUS turned into a fog volume named density, sourced by a PyroSolver
whose second source entry reads that density into the temperature field too, so the smoke is hot and
rises. The stage is read by flattening the GeoToUSD to a .usda through a probe USDWrite and opening it
with pxr; the top of the extent of its Volume prims tells how far the smoke has risen.

Sections, run once with Use Gpu On and once with it Off:
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the scene view with no
    error; the smoke at LAST_FRAME reaches higher than at the first shot frame;
  - scrub: back to frame SCRUB_FRAME, the stage holds the smoke as high as it was after playback;
  - edit: Buoyancy Scale goes to 0, and frame SCRUB_FRAME then holds smoke that has not risen as far,
    so the simulation started over. Buoyancy Scale is then put back.
Screenshots: m542_pyro_smoke_<pass>_f12.png, _f24.png and _f48.png in $NATRON_GUI_TEST_OUT, <pass>
being gpu and cpu. The gpu pass notes whether a GPU solved it: without a usable one the CPU solves.
That is read from natron.log, where GPU compute reports whether it came up, and from the solver's
warning, polled while each frame is shown: a later render of a kept frame clears that warning, so it
cannot be read once playback is over.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m542_pyro_smoke.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 48
SCRUB_FRAME = 10
SHOT_FRAMES = (12, 24, 48)
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
# How much higher, in world units, the smoke must reach to count as having risen further.
RISE_MARGIN = 0.05
# GeoPrimitive's Type, and PyroSolver's Use Gpu.
SHAPE_SPHERE = 3
USE_GPU_ON = 1
USE_GPU_OFF = 2
DEFAULT_BUOYANCY = 1.0
GPU_READY = "GPU compute ready on "
GPU_UNAVAILABLE = "GPU compute is unavailable: "
GPU_WARNING = "GPU is not available"

try:
    from pxr import Usd, UsdGeom

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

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
    fog = make("VDBFromPolygons", 0, 100)
    require(fog.connectInput(0, sphere), "connect the GeoPrimitive into the VDBFromPolygons")
    param(fog, "fogVDB").setValue(True)
    param(fog, "distanceVDB").setValue(False)
    param(fog, "fogName").setValue("density")
    param(fog, "voxelSize").setValue(VOXEL_SIZE)
    solver = make("PyroSolver", 0, 200)
    require(solver.connectInput(0, fog), "connect the VDBFromPolygons into the PyroSolver")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    # The second source entry targets temperature; reading the density volume into it makes the smoke hot.
    param(solver, "source2SourceVolume").setValue("density")
    to_usd = make("GeoToUSD", 0, 300)
    require(to_usd.connectInput(0, solver), "connect the PyroSolver into the GeoToUSD")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 300, 300)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")
    buoyancy = param(solver, "buoyancyScale")
    use_gpu = param(solver, "useGpu")
    counter = [0]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def synced_at_ms():
        v = view()
        return (v.property("natronSceneSyncedAtMs") or 0) if v is not None else 0

    def now_ms():
        return int(time.time() * 1000)

    def read_stage(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "smoke%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def smoke_top(frame):
        """The highest y of the extents of the stage's Volume prims at frame."""
        stage = read_stage(frame)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % frame)
        top = None
        for prim in stage.Traverse():
            if prim.GetTypeName() != "Volume":
                continue
            extent = UsdGeom.Boundable(prim).GetExtentAttr().Get()
            if extent:
                top = extent[1][1] if top is None else max(top, extent[1][1])
        require(top is not None, "the stage at frame %d holds a volume with an extent" % frame)
        return top

    gpu_warnings = []

    def note_gpu_warning():
        message = solver.getPersistentMessage() or ""
        if GPU_WARNING in message and not gpu_warnings:
            gpu_warnings.append(message)

    def shown(frame, asked_ms):
        note_gpu_warning()
        return app.timelineGetTime() == frame and synced_at_ms() >= asked_ms and scene_drawn()

    def gpu_log_line():
        """The line of natron.log saying whether GPU compute came up, or None; no Python API tells."""
        path = os.path.join(OUT, "natron.log")
        if not os.path.isfile(path):
            return None
        with open(path, errors="replace") as f:
            for line in f:
                if GPU_READY in line or GPU_UNAVAILABLE in line:
                    return line.strip()
        return None

    def show(frame):
        """Moves the timeline to frame and waits for the scene view to show it."""
        asked_ms = now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def solve_pass(name):
        section("playback (%s)" % name)
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
            if frame in SHOT_FRAMES:
                yield ("sleep", SETTLE_MS)
                shot("m542_pyro_smoke_%s_f%d.png" % (name, frame))
        report("NOTE %s: frames 1 to %d shown in %.2f s" % (name, LAST_FRAME, time.monotonic() - started))
        if name == "gpu":
            line = gpu_log_line()
            if gpu_warnings:
                report("NOTE gpu: the CPU solved: %s" % gpu_warnings[0])
            elif line is None:
                report("NOTE gpu: natron.log says neither %r nor %r; whether a GPU solved is unknown"
                       % (GPU_READY.strip(), GPU_UNAVAILABLE.strip()))
            elif GPU_UNAVAILABLE in line:
                report("NOTE gpu: the CPU solved: %s" % line)
            else:
                report("NOTE gpu: solved on the GPU (%s; the solver posted no GPU warning)" % line)
        first = smoke_top(SHOT_FRAMES[0])
        last = smoke_top(LAST_FRAME)
        check(last > first + RISE_MARGIN,
              "%s: the smoke at frame %d reaches higher than at frame %d (%.3f, %.3f)" % (name, LAST_FRAME, SHOT_FRAMES[0], last, first))
        played = smoke_top(SCRUB_FRAME)

        section("scrub (%s)" % name)
        yield from show(SCRUB_FRAME)
        scrubbed = smoke_top(SCRUB_FRAME)
        check(abs(scrubbed - played) < 1e-6,
              "%s: frame %d holds the smoke it held after playback (%.4f, %.4f)" % (name, SCRUB_FRAME, scrubbed, played))

        section("edit (%s)" % name)
        buoyancy.setValue(0.0)
        yield from show(SCRUB_FRAME)
        still = smoke_top(SCRUB_FRAME)
        check(still < played - RISE_MARGIN,
              "%s: with Buoyancy Scale 0, frame %d is solved again and the smoke stays lower (%.3f, %.3f)"
              % (name, SCRUB_FRAME, still, played))
        buoyancy.setValue(DEFAULT_BUOYANCY)

    def steps():
        section("setup")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        use_gpu.setValue(USE_GPU_ON)
        yield from solve_pass("gpu")
        use_gpu.setValue(USE_GPU_OFF)
        yield from solve_pass("cpu")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
