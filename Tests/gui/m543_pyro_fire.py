"""A burning sphere in the GUI: GeoPrimitive sphere -> VDBFromPolygons (fog) -> PyroSolver -> GeoToUSD -> Viewer1.

Graph: a sphere of radius SPHERE_RADIUS turned into a fog volume named flame. The PyroSolver's first
source entry reads it into the flame field and its second into the temperature field, so the sphere
burns: Create Flame Field is on, Emit Density From Flame turns the flame into smoke, and Add
Expansion pushes the burning gas outward. The output stage is read by flattening the GeoToUSD to a
.usda through a probe USDWrite and opening it with pxr. The field guide is display-only: the scene
view draws it while the PyroSolver's settings panel is open, in a layer of its own whose identifier
the view publishes as natronGeoNodeGuideLayer, and the guide is read from that layer.

Sections:
  - temperature plane: the PyroSolver's panel is opened, and Field Guide set to Temperature, drawn
    as a Plane through z = 0. The timeline steps through frames 1 to LAST_FRAME, each shown in the
    scene view with no error. At LAST_FRAME the view's guide layer holds the guide as a guide-purpose
    mesh lying in the plane, coloured with more than one colour, and the output stage holds the
    exported volumes and no guide geometry;
  - compute guide range: Compute Guide Range sets Guide Range from the last solved frame, to a
    range whose top is above 0;
  - active region: Field Guide Active Region. A guide edit only redraws: without stepping the
    frames again, the view's guide layer holds the guide as curves, six per active tile, and the
    output stage still holds no guide geometry.
Screenshots: m543_pyro_fire_temperature_plane_f12.png, m543_pyro_fire_temperature_plane_f24.png and
m543_pyro_fire_active_region.png in $NATRON_GUI_TEST_OUT. Use Gpu is On; without a usable GPU
the CPU solves, which is noted from natron.log and from the solver's warning, polled while each
frame is shown.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m543_pyro_fire.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 24
SHOT_FRAMES = (12, 24)
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
PLANE_TOLERANCE = 1e-4
# GeoPrimitive's Type, PyroSolver's Use Gpu, and PyroSolver's Field Guide, Visualize As and Plane Orientation.
SHAPE_SPHERE = 3
USE_GPU_ON = 1
GUIDE_TEMPERATURE = 2
GUIDE_ACTIVE_REGION = 11
VISUALIZE_PLANE = 1
PLANE_XY = 0
GPU_READY = "GPU compute ready on "
GPU_UNAVAILABLE = "GPU compute is unavailable: "
GPU_WARNING = "GPU is not available"

try:
    from pxr import Sdf, Usd, UsdGeom
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import OUT, check, close_all_panels, finish, plugin_problem, report, require, run, section, shot, widgets_of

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
    param(fog, "fogName").setValue("flame")
    param(fog, "voxelSize").setValue(VOXEL_SIZE)
    solver = make("PyroSolver", 0, 200)
    require(solver.connectInput(0, fog), "connect the VDBFromPolygons into the PyroSolver")
    param(solver, "voxelSize").setValue(VOXEL_SIZE)
    param(solver, "numberOfSources").setValue(2)
    param(solver, "source1SourceVolume").setValue("flame")
    param(solver, "source1TargetField").setValue("flame")
    param(solver, "source2SourceVolume").setValue("flame")
    param(solver, "source2TargetField").setValue("temperature")
    param(solver, "createFlameField").setValue(True)
    param(solver, "emitDensityFromFlame").setValue(True)
    param(solver, "addExpansion").setValue(True)
    param(solver, "useGpu").setValue(USE_GPU_ON)
    param(solver, "visualizeAs").setValue(VISUALIZE_PLANE)
    param(solver, "planeOrientation").setValue(PLANE_XY)
    param(solver, "planePosition").set(0.0, 0.0, 0.0)
    param(solver, "guideRange").set(0.0, 1.0)
    param(solver, "fieldGuide").setValue(GUIDE_TEMPERATURE)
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
    field_guide = param(solver, "fieldGuide")
    guide_range = param(solver, "guideRange")
    compute_guide_range = param(solver, "computeGuideRange")
    counter = [0]
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        if not any(x is views[0] for x in _held):
            _held.append(views[0])
        return views[0]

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
        path = os.path.join(work_dir, "fire%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def prims_of(stage, type_name):
        return [prim for prim in stage.Traverse() if prim.GetTypeName() == type_name]

    def guide_entry():
        """The view's summary of the PyroSolver's guide as [points, width, version], or None."""
        v = view()
        guides = (v.property("natronGeoGuides") or {}) if v is not None else {}
        return guides.get("NodeGuide:" + solver.getScriptName())

    def guides_settled_at(frame):
        """Whether the view's guides were built at frame, with no newer build under way."""
        v = view()
        if v is None or v.property("natronGeoNodeGuidePending"):
            return False
        built = v.property("natronGeoNodeGuideFrame")
        return built is not None and int(round(built)) == frame

    def guide_version():
        entry = guide_entry()
        return entry[2] if entry else None

    def guide_stage():
        """The view's node guide layer opened as a stage, or None."""
        v = view()
        identifier = v.property("natronGeoNodeGuideLayer") if v is not None else None
        layer = Sdf.Layer.Find(identifier) if identifier else None
        return Usd.Stage.Open(layer) if layer is not None else None

    def active_region_authored():
        stage = guide_stage()
        return stage is not None and bool(prims_of(stage, "BasisCurves")) and not prims_of(stage, "Mesh")

    def painted_since_now():
        """A poll true once the view, its scene current, has painted twice after the call."""
        v = view()
        start = int(v.property("natronScenePaintCount") or 0) if v is not None else 0

        def poll():
            v = view()
            if v is None or not scene_drawn() or v.property("natronSceneOutOfDate"):
                if v is not None:
                    v.update()
                return False
            if int(v.property("natronScenePaintCount") or 0) >= start + 2:
                return True
            v.update()
            return False

        return poll

    def all_guides(prims):
        return all(UsdGeom.Imageable(prim).ComputePurpose() == UsdGeom.Tokens.guide for prim in prims)

    def check_output_has_no_guide(what):
        stage = read_stage(LAST_FRAME)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % LAST_FRAME)
        check(len(prims_of(stage, "Volume")) > 0, "the output stage at frame %d holds the exported volumes" % LAST_FRAME)
        check(not prims_of(stage, "Mesh") and not prims_of(stage, "BasisCurves") and not prims_of(stage, "Points"),
              "with the %s guide the output stage holds no guide geometry" % what)

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return views[0] if views else None

    def node_panel(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        _held.append(panel)
                        return panel
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                _held.append(panel)
                return panel
        return None

    def open_panel(node):
        """Steps that open node's settings panel on its own, retrying once; returns whether it opened.
        showSelectedNodeSettingsPanel does nothing unless node is the only selected node."""
        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is None or not QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel"):
                report("NOTE showSelectedNodeSettingsPanel was not invoked (attempt %d)" % (attempt + 1))
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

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
        """Moves the timeline to frame and waits for the scene view to show it, the frame being solved by then.
        Seeking the frame already shown syncs nothing new, so a sync from before the seek then counts."""
        asked_ms = 0 if app.timelineGetTime() == frame else now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def play(name, shots):
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
            if frame in shots:
                yield ("sleep", SETTLE_MS)
                shot("m543_pyro_fire_%s_f%d.png" % (name, frame))
        report("NOTE %s: frames 1 to %d shown in %.2f s" % (name, LAST_FRAME, time.monotonic() - started))

    def check_plane():
        check_output_has_no_guide("Temperature plane")
        stage = guide_stage()
        check(stage is not None, "the scene view publishes its node guide layer (%r)" % (view().property("natronGeoNodeGuideLayer"),))
        if stage is None:
            return
        meshes = prims_of(stage, "Mesh")
        check(len(meshes) > 0, "the Temperature plane guide is a mesh in the view's guide layer")
        if not meshes:
            return
        check(all_guides(meshes), "the plane guide is drawn with the guide purpose")
        points = []
        colours = set()
        for prim in meshes:
            points.extend(UsdGeom.Mesh(prim).GetPointsAttr().Get() or [])
            for c in UsdGeom.Gprim(prim).GetDisplayColorAttr().Get() or []:
                colours.add((round(c[0], 3), round(c[1], 3), round(c[2], 3)))
        check(len(points) > 0 and len(points) % 4 == 0, "the plane guide is made of quads (%d points)" % len(points))
        off = [p for p in points if abs(p[2]) > PLANE_TOLERANCE]
        check(not off, "every point of the plane guide lies at z = 0 (%d do not)" % len(off))
        check(len(colours) > 1, "the plane guide shows the temperature varying (%d colours)" % len(colours))

    def check_active_region():
        stage = guide_stage()
        check(stage is not None, "the scene view publishes its node guide layer")
        if stage is not None:
            check(not prims_of(stage, "Mesh"), "with the Active Region guide the guide layer holds no plane mesh")
            curves = prims_of(stage, "BasisCurves")
            check(len(curves) > 0, "the Active Region guide is curves in the view's guide layer")
            check(all_guides(curves), "the Active Region guide is drawn with the guide purpose")
            count = 0
            for prim in curves:
                count += len(UsdGeom.BasisCurves(prim).GetCurveVertexCountsAttr().Get() or [])
            check(count > 0 and count % 6 == 0, "the Active Region guide draws six curves per tile (%d curves)" % count)
            report("NOTE active region: %d tiles at frame %d" % (count // 6, LAST_FRAME))
        check_output_has_no_guide("Active Region")

    def note_gpu():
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

    def steps():
        section("setup")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("temperature plane")
        opened = yield from open_panel(solver)
        require(opened, "the PyroSolver's settings panel opens")
        yield from play("temperature_plane", SHOT_FRAMES)
        note_gpu()
        ok = yield ("until", lambda: guides_settled_at(LAST_FRAME) and (guide_entry() or [0])[0] > 0, POLL_TIMEOUT_S)
        check(ok, "the scene view draws the PyroSolver's guide at frame %d (%r)" % (LAST_FRAME, view().property("natronGeoNodeGuideNotes")))
        check_plane()

        section("compute guide range")
        guide_range.set(-2.0, -1.0)
        compute_guide_range.trigger()
        # The range is computed on a worker and set once it is done.
        ok = yield ("until", lambda: guide_range.getValue(1) != -1.0, POLL_TIMEOUT_S)
        low, high = guide_range.getValue(0), guide_range.getValue(1)
        check(ok and high > 0.0 and high >= low, "Compute Guide Range sets the range from the solved temperature (%.4f, %.4f)" % (low, high))
        report("NOTE computed guide range: %.4f to %.4f" % (low, high))

        section("active region")
        before = guide_version()
        field_guide.setValue(GUIDE_ACTIVE_REGION)
        ok = yield ("until", lambda: guides_settled_at(LAST_FRAME) and guide_version() is not None and guide_version() != before, POLL_TIMEOUT_S)
        check(ok, "switching to the Active Region guide redraws the guide at frame %d without stepping the frames" % LAST_FRAME)
        check(app.timelineGetTime() == LAST_FRAME, "the timeline stays at frame %d" % LAST_FRAME)
        ok = yield ("until", active_region_authored, POLL_TIMEOUT_S)
        check(ok, "the Active Region curves reach the view's guide layer")
        ok = yield ("until", painted_since_now(), POLL_TIMEOUT_S)
        check(ok, "the scene view paints the Active Region guide")
        yield ("sleep", SETTLE_MS)
        shot("m543_pyro_fire_active_region.png")
        check_active_region()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
