"""A shaped smoke plume in the GUI: GeoPrimitive sphere -> VDBFromPolygons (fog) -> PyroSolver -> GeoToUSD -> Viewer1.

Graph: as in m542_pyro_smoke.py, a sphere of radius SPHERE_RADIUS turned into a fog volume named density,
read by the PyroSolver into its density field and, through the second source entry, into its temperature
field, so the smoke is hot and rises and Shredding has a temperature to work across. The output stage is
read by flattening the GeoToUSD to a .usda through a probe USDWrite and opening it with pxr. The shape
guide is display-only: the scene view draws it while the PyroSolver's settings panel is open, in a layer
of its own, and publishes a summary of it as natronGeoGuides.

Sections:
  - unshaped: Disturbance, Turbulence and Shredding at 0 and no shape guide; the timeline is moved to
    LAST_FRAME and the output stage's extent and volume files are read;
  - shape page: the PyroSolver's panel is opened on its Shape page, which holds the Disturbance Force,
    Turbulence Force, Shredding Force, Shape Advanced and Shape Guides groups, each header on screen inside a 1920x1080
    window; the page is shot;
  - shaped: Disturbance (Block-Based), Turbulence and Shredding at visible amounts, the timeline stepped
    through frames 1 to LAST_FRAME with no error on the scene view or on the node, then shot. The output
    stage at LAST_FRAME differs from the unshaped one, in its extent or in the volume files it names;
  - shape guide: Shape Guide set to Turbulence, drawn as a Plane through z = 0. The view's summary of
    the node's guides then holds points, the view paints it, and the output stage still holds no guide
    geometry. The view is shot.
Screenshots: m544_pyro_shape_page.png, m544_pyro_shape_shaped_f24.png and m544_pyro_shape_guide_f24.png
in $NATRON_GUI_TEST_OUT. Use Gpu is On; without a usable GPU the CPU solves, which is noted from
natron.log and from the solver's warning, polled while each frame is shown.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m544_pyro_shape.py
"""
import hashlib
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
LAST_FRAME = 24
SPHERE_RADIUS = 0.5
VOXEL_SIZE = 0.1
# How far, in world units, an extent must move to count as different.
EXTENT_MARGIN = 1e-3
SCREEN_WIDTH = 1920
SCREEN_HEIGHT = 1080
# Visible amounts of the three shaping forces.
DISTURBANCE_AMOUNT = 5.0
TURBULENCE_AMOUNT = 3.0
SHREDDING_AMOUNT = 1.0
# GeoPrimitive's Type, PyroSolver's Use Gpu, a shaping force's mode, and PyroSolver's Shape Guide,
# Shape Guide Visualize As and Shape Guide Plane Orientation.
SHAPE_SPHERE = 3
USE_GPU_ON = 1
MODE_BLOCK_BASED = 1
GUIDE_NONE = 0
GUIDE_TURBULENCE = 2
VISUALIZE_PLANE = 1
PLANE_XY = 0
GPU_READY = "GPU compute ready on "
GPU_UNAVAILABLE = "GPU compute is unavailable: "
GPU_WARNING = "GPU is not available"
# The Shape page's groups: script name and the label they show.
SHAPE_GROUPS = (
    ("disturbanceForce", "Disturbance Force"),
    ("turbulenceForce", "Turbulence Force"),
    ("shreddingForce", "Shredding Force"),
    ("shapeAdvanced", "Shape Advanced"),
    ("shapeGuides", "Shape Guides"),
)

try:
    from pxr import Usd, UsdGeom
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTabWidget

    from guitest import OUT, check, class_name, close_all_panels, finish, plugin_problem, report, require, run, section, shot, widgets_of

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
    # The second source entry targets temperature; reading the density volume into it makes the smoke hot
    # and gives Shredding the temperature field its threshold reads.
    param(solver, "numberOfSources").setValue(2)
    param(solver, "source1SourceVolume").setValue("density")
    param(solver, "source2SourceVolume").setValue("density")
    param(solver, "source2TargetField").setValue("temperature")
    param(solver, "useGpu").setValue(USE_GPU_ON)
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
    disturbance = param(solver, "disturbance")
    disturbance_mode = param(solver, "disturbanceMode")
    turbulence = param(solver, "turbulence")
    shredding = param(solver, "shredding")
    shape_guide = param(solver, "shapeGuide")
    guide_visualize_as = param(solver, "shapeGuideVisualizeAs")
    guide_orientation = param(solver, "shapeGuidePlaneOrientation")
    guide_position = param(solver, "shapeGuidePlanePosition")
    guide_range = param(solver, "shapeGuideRange")
    guide_compute_range = param(solver, "shapeGuideComputeRange")
    counter = [0]
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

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
        path = os.path.join(work_dir, "shape%d.usda" % counter[0])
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

    def plume_stats(frame):
        """The output stage at frame as (extent, files): the union of the extents of its Volume prims as
        six numbers, and a digest of each volume file the prims name that exists on disk."""
        stage = read_stage(frame)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % frame)
        low = [None] * 3
        high = [None] * 3
        digests = []
        for prim in stage.Traverse():
            if prim.GetTypeName() != "Volume":
                continue
            extent = UsdGeom.Boundable(prim).GetExtentAttr().Get()
            if extent:
                for i in range(3):
                    low[i] = extent[0][i] if low[i] is None else min(low[i], extent[0][i])
                    high[i] = extent[1][i] if high[i] is None else max(high[i], extent[1][i])
        for prim in stage.Traverse():
            attr = prim.GetAttribute("filePath")
            path = attr.Get() if attr else None
            path = getattr(path, "resolvedPath", None) or (str(path) if path else "")
            if path and os.path.isfile(path):
                with open(path, "rb") as f:
                    digests.append(hashlib.sha1(f.read()).hexdigest())
        require(low[0] is not None, "the stage at frame %d holds a volume with an extent" % frame)
        return tuple(low + high), tuple(sorted(digests))

    def guide_entry():
        """The view's summary of the PyroSolver's guides as [points, width, version], or None."""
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

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def node_panel(node):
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
            if label in (panel.windowTitle() or ""):
                return hold(panel)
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

    def panel_tabs():
        panel = node_panel(solver)
        if panel is None:
            return None
        tabs = [t for t in panel.findChildren(QTabWidget) if t.count() > 0]
        return hold(tabs[0]) if tabs else None

    def show_tab(name):
        """Shows the panel's page called name; returns whether there is one."""
        tabs = panel_tabs()
        if tabs is None:
            return False
        for i in range(tabs.count()):
            if tabs.tabText(i).replace("&", "") == name:
                tabs.setCurrentIndex(i)
                QApplication.processEvents()
                return True
        return False

    def page_labels():
        """The knob labels on the current page that are on screen, as (text, widget)."""
        tabs = panel_tabs()
        page = hold(tabs.currentWidget()) if tabs is not None else None
        found = []
        if page is None:
            return found
        for w in page.findChildren(QLabel):
            try:
                if class_name(w) != "ClickableLabel" or not w.isVisible():
                    continue
                text = w.text().replace("&", "").strip()
            except RuntimeError:
                continue
            if text:
                found.append((text, hold(w)))
        return found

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

    def show(frame):
        """Moves the timeline to frame and waits for the scene view to show it, the frame being solved by then.
        Seeking the frame already shown syncs nothing new, so a sync from before the seek then counts."""
        asked_ms = 0 if app.timelineGetTime() == frame else now_ms()
        py_viewer.seek(frame)
        ok = yield ("until", lambda: shown(frame, asked_ms), POLL_TIMEOUT_S)
        v = view()
        check(ok, "the scene view shows frame %d (%r)" % (frame, v.property("natronSceneError") if v else None))

    def play():
        started = time.monotonic()
        for frame in range(1, LAST_FRAME + 1):
            yield from show(frame)
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))

    def solver_error():
        """The solver's message with the GPU fallback warning taken out; empty when it solved cleanly."""
        message = solver.getPersistentMessage() or ""
        return "" if GPU_WARNING in message else message

    def extents_differ(a, b):
        return any(abs(x - y) > EXTENT_MARGIN for x, y in zip(a, b))

    def check_shape_page():
        tabs = panel_tabs()
        names = [tabs.tabText(i).replace("&", "") for i in range(tabs.count())] if tabs is not None else []
        check("Shape" in names, "the PyroSolver's panel has a Shape page (%r)" % (names,))
        require(show_tab("Shape"), "the Shape page is shown")
        for name, label in SHAPE_GROUPS:
            check(param(solver, name).getLabel() == label, "the %s group is labelled %s" % (name, label))
            param(solver, name).setOpened(True)
        QApplication.processEvents()
        labels = page_labels()
        window = panel_tabs().window()
        check(window.width() <= SCREEN_WIDTH and window.height() <= SCREEN_HEIGHT,
              "the window holding the Shape page fits %dx%d (%dx%d)" % (SCREEN_WIDTH, SCREEN_HEIGHT, window.width(), window.height()))
        for name, label in SHAPE_GROUPS:
            headers = [w for text, w in labels if text == label]
            check(bool(headers), "the %s group's header is on the Shape page" % label)
            if headers:
                top_left = headers[0].mapTo(window, headers[0].rect().topLeft())
                bottom_right = headers[0].mapTo(window, headers[0].rect().bottomRight())
                check(0 <= top_left.x() and bottom_right.x() < SCREEN_WIDTH,
                      "the %s group's header lies inside the %d px wide window (x %d to %d)"
                      % (label, SCREEN_WIDTH, top_left.x(), bottom_right.x()))
        page = hold(panel_tabs().currentWidget())
        check(page.width() <= SCREEN_WIDTH, "the Shape page is at most %d px wide (%d)" % (SCREEN_WIDTH, page.width()))
        report("NOTE the Shape page is %dx%d with its groups open, in a %dx%d window"
               % (page.width(), page.height(), window.width(), window.height()))

    def steps():
        section("setup")
        require(viewer.connectInput(0, to_usd), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")

        section("shape page")
        opened = yield from open_panel(solver)
        require(opened, "the PyroSolver's settings panel opens")
        check_shape_page()
        yield ("sleep", SETTLE_MS)
        shot("m544_pyro_shape_page.png")

        section("unshaped")
        disturbance.setValue(0.0)
        turbulence.setValue(0.0)
        shredding.setValue(0.0)
        shape_guide.setValue(GUIDE_NONE)
        yield from show(LAST_FRAME)
        unshaped_extent, unshaped_files = plume_stats(LAST_FRAME)
        report("NOTE unshaped extent at frame %d: %r" % (LAST_FRAME, unshaped_extent))
        check(solver_error() == "", "the unshaped solve leaves no error on the PyroSolver (%r)" % solver_error())

        section("shaped")
        disturbance_mode.setValue(MODE_BLOCK_BASED)
        disturbance.setValue(DISTURBANCE_AMOUNT)
        turbulence.setValue(TURBULENCE_AMOUNT)
        shredding.setValue(SHREDDING_AMOUNT)
        yield from play()
        note_gpu()
        check(solver_error() == "", "the shaped solve completes with no error on the PyroSolver (%r)" % solver_error())
        v = view()
        check(v is not None and not v.property("natronSceneError"),
              "the scene view shows the shaped plume with no error (%r)" % (v.property("natronSceneError") if v else None))
        yield ("sleep", SETTLE_MS)
        shot("m544_pyro_shape_shaped_f%d.png" % LAST_FRAME)
        shaped_extent, shaped_files = plume_stats(LAST_FRAME)
        report("NOTE shaped extent at frame %d: %r" % (LAST_FRAME, shaped_extent))
        differs = extents_differ(unshaped_extent, shaped_extent) or unshaped_files != shaped_files
        check(differs, "the shaped plume at frame %d differs from the unshaped one (extent %r against %r, %d volume files against %d)"
              % (LAST_FRAME, shaped_extent, unshaped_extent, len(shaped_files), len(unshaped_files)))

        section("shape guide")
        guide_visualize_as.setValue(VISUALIZE_PLANE)
        guide_orientation.setValue(PLANE_XY)
        guide_position.set(0.0, 0.0, 0.0)
        guide_range.set(-2.0, -1.0)
        shape_guide.setValue(GUIDE_TURBULENCE)
        ok = yield ("until", lambda: guides_settled_at(LAST_FRAME) and (guide_entry() or [0])[0] > 0, POLL_TIMEOUT_S)
        check(ok, "the scene view draws the Turbulence shape guide at frame %d (%r)"
              % (LAST_FRAME, view().property("natronGeoNodeGuideNotes")))
        check(app.timelineGetTime() == LAST_FRAME, "the timeline stays at frame %d" % LAST_FRAME)
        guide_compute_range.trigger()
        # The range is computed on a worker and set once it is done.
        ok = yield ("until", lambda: guide_range.getValue(1) != -1.0, POLL_TIMEOUT_S)
        low, high = guide_range.getValue(0), guide_range.getValue(1)
        report("NOTE computed shape guide range: %.4f to %.4f" % (low, high))
        if not (ok and high >= low):
            guide_range.set(0.0, 1.0)
        ok = yield ("until", painted_since_now(), POLL_TIMEOUT_S)
        check(ok, "the scene view paints the Turbulence shape guide")
        yield ("sleep", SETTLE_MS)
        shot("m544_pyro_shape_guide_f%d.png" % LAST_FRAME)
        stage = read_stage(LAST_FRAME)
        require(stage is not None, "the GeoToUSD flattens to a stage at frame %d" % LAST_FRAME)
        check(bool(prims_of(stage, "Volume")), "the output stage holds the exported volumes")
        check(not prims_of(stage, "Mesh") and not prims_of(stage, "BasisCurves") and not prims_of(stage, "Points"),
              "with the Turbulence shape guide the output stage holds no guide geometry")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
