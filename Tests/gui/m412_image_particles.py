"""Image particles in the GUI: sparks blown off a title in 2D, and the particle fountain seen through a camera.

Scene A, 2D sparks: Text -> ParticleEmitImage (Emit From Alpha, Image input) inside a ParticleSolver block
whose ParticleSolverEnd has Space 2D. createLoopPair("ParticleSolver", None, text) builds the emitter and
sets that Space, since its source is an image. The body is ParticleEmitImage -> ParticleKernel (pscale and a low Alpha)
-> ParticleForce (upward lift) -> ParticleWind (sideways) -> ParticleNoise. ParticleSolverEnd -> ParticleRender
(Space 2D, Additive, motion blur) -> Merge (A) over the Text merged faintly over a dark Constant (B) ->
Viewer1. The ParticleKernel makes the sparks orange-yellow and half transparent. The same stream goes
through GeoToUSD and a probe USDWrite so pxr can read the particles' P.

Scene B, 3D fountain through a camera: the fountain of m405_particles.py (ParticleEmit from a raised grid)
built by createLoopPair("ParticleSolver", None, grid), with ParticleKernel (pscale) and ParticleForce
(gravity) in a second solver block, ParticleSolverEnd Space 3D ->
ParticleRender (Space 3D) with a USDCamera on its Camera input.

Images are read by writing a node to a Write: a .pfm (float, linear) when the build writes one, else an
8-bit .png, for which the energy tolerances are wider.

Checks:
  - pair: both createLoopPair("ParticleSolver", None, source) calls give a ParticleSolverBegin, a
    ParticleSolverEnd and an emitter: a ParticleEmitImage with the End's Space 2D for the Text, a
    ParticleEmit for the grid;
  - sparks, stage: at SPARK_FRAME the stream holds particles and every P has z == 0;
  - sparks, image: the render has the Text's size; its energy is non-zero where the text was and beyond
    it to the right (the wind) and above it (the lift);
  - sparks, motion blur: switching Motion Blur Samples from 1 to MOTION_BLUR_SAMPLES changes the image
    and keeps the total energy within a few percent;
  - fountain: at FOUNTAIN_FRAME the render has lit pixels, mostly in the frame's centre region; moving
    the camera to FAR_CAMERA_Z from NEAR_CAMERA_Z reduces the lit area.
Screenshots in $NATRON_GUI_TEST_OUT: m412-sparks-frame24.png (the viewer on the comp, enlarged and zoomed
onto the text and the plume)
and m412-fountain-camera.png (the viewer on ParticleRender's image).

Usage: Tests/gui/run-gui-test.sh Tests/gui/m412_image_particles.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 1500
LAST_FRAME = 48
SPARK_FRAME = 24
FOUNTAIN_FRAME = 30
TEXT_ID = "net.fxarena.openfx.Text"
TITLE = "SPARKS"
FONT_SIZE = 128
# The Text's top-left corner: left of centre so the text and the plume the wind blows right are centred.
TEXT_CENTER = (520.0, 540.0)
TEXT_MIX = 0.35
PLATE = (0.03, 0.035, 0.045, 1.0)
SPARK_BIRTH_RATE = 3000.0
SPARK_LIFE = 2.0
SPARK_PSCALE = 4.0
SPARK_ALPHA = 0.4
SPARK_COLOUR = (1.0, 0.6, 0.15)
LIFT = (0.0, 150.0, 0.0)
WIND = (600.0, 0.0, 0.0)
CURL_FREQUENCY = 0.01
CURL_AMPLITUDE = 300.0 * CURL_FREQUENCY
MOTION_BLUR_SAMPLES = 8
BIRTH_RATE = 2000.0
LIFE = 1.2
LIFE_VARIANCE = 0.2
INITIAL_VELOCITY = (0.0, 6.0, 0.0)
VELOCITY_VARIANCE = (1.5, 1.5, 1.5)
GRID_HEIGHT = 0.5
FOUNTAIN_PSCALE = 0.06
GRAVITY = (0.0, -9.8, 0.0)
NEAR_CAMERA_Z = 12.0
FAR_CAMERA_Z = 24.0
CAMERA_Y = 1.4
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
GRID_STRIDE = 4
LIT_MIN = 0.003
TEXT_VISIBLE = 0.1
ENERGY_TOLERANCE = 0.05
ENERGY_TOLERANCE_8BIT = 0.15
MIN_REGION_SHARE = 0.01
MIN_TEXT_SHARE = 0.15
MIN_CENTRE_SHARE = 0.5
MIN_CHANGED_CELLS = 200
CAMERA_AREA_RATIO_MAX = 0.9
MARGIN_PX = 20
# The share of the lit samples left out at each side when framing the sparks, and the room kept around them.
FRAME_QUANTILE = 0.02
FRAME_FILL = 0.92
# GeoPrimitive's Type, GeoKernel's Run Over, ParticleSolverBegin's Method, the Space menus.
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
SOLVER_SPACE_2D = 1
RENDER_SPACE_3D = 0
RENDER_SPACE_2D = 1
BLEND_ADDITIVE = 1
SIZE_MODE_PSCALE = 2
PAIR_KIND = "ParticleSolver"
BEGIN_ID = "ParticleSolverBegin"
END_ID = "ParticleSolverEnd"

try:
    from array import array

    from PySide6.QtCore import Q_ARG, QMetaObject, Qt
    from PySide6.QtGui import QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QSplitter
    from pxr import Usd, UsdGeom

    import guitest as gt
    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return hold(p)

    def soft_param(node, name):
        """A parameter that may be absent: reports a note instead of failing."""
        p = node.getParam(name)
        if p is None:
            report("NOTE %s has no %s parameter" % (node.getScriptName(), name))
        return hold(p)

    app.getProjectParam("frameRange").set(1, LAST_FRAME)
    fps = float(app.getProjectParam("frameRate").getValue())
    require(fps > 0.0, "the project has a frame rate (%r)" % fps)

    def solver_block(x, empty_type, source):
        """An empty point stream into a ParticleSolver pair built from source; returns (begin, end, emitter)."""
        empty = make("GeoPrimitive", x, 0)
        param(empty, "type").setValue(empty_type)
        clear = make("GeoKernel", x, 100)
        require(clear.connectInput(0, empty), "connect the cube into the kernel that removes its points")
        param(clear, "runOver").setValue(RUN_OVER_POINTS)
        param(clear, "snippet").setValue(EMPTY_STREAM)
        pair = app.createLoopPair(PAIR_KIND, None, source)
        require(len(pair) == 3, "createLoopPair(%r) returns the begin, the end and the emitter (%d)" % (PAIR_KIND, len(pair)))
        begin, end, emitter = pair
        begin.setPosition(x, 200)
        emitter.setPosition(x, 300)
        end.setPosition(x, 900)
        require(begin.connectInput(0, clear), "connect the empty stream into the ParticleSolverBegin")
        end.disconnectInput(0)
        return begin, end, emitter

    # Scene A: sparks off a title.
    text = make(TEXT_ID, 700, 0)
    text_param = soft_param(text, "text")
    if text_param is not None:
        text_param.setValue(TITLE)
    param(text, "size").setValue(FONT_SIZE)
    param(text, "center").set(*TEXT_CENTER)

    begin_a, end_a, sparks = solver_block(0, SHAPE_CUBE, text)
    require(sparks.getPluginID().endswith("ParticleEmitImage"), "createLoopPair builds a ParticleEmitImage for the Text (%s)"
            % sparks.getPluginID())
    built_space_a = param(end_a, "space").getValue()
    param(sparks, "emitFrom").setValue(0)  # Alpha
    param(sparks, "birthRate").setValue(SPARK_BIRTH_RATE)
    param(sparks, "initialVelocity").set(0.0, 0.0, 0.0)
    param(sparks, "life").setValue(SPARK_LIFE)

    size_a = make("ParticleKernel", 0, 400)
    require(size_a.connectInput(0, sparks), "connect the ParticleEmitImage into the ParticleKernel")
    param(size_a, "snippet").setValue("f@pscale = %g; f@Alpha = %g; v@Cd = set(%g, %g, %g);"
                                      % ((SPARK_PSCALE, SPARK_ALPHA) + SPARK_COLOUR))
    lift = make("ParticleForce", 0, 500)
    require(lift.connectInput(0, size_a), "connect the ParticleKernel into the ParticleForce")
    param(lift, "pixelGravity").set(*LIFT)
    wind = make("ParticleWind", 0, 600)
    require(wind.connectInput(0, lift), "connect the ParticleForce into the ParticleWind")
    param(wind, "pixelWind").set(*WIND)
    curl = make("ParticleNoise", 0, 700)
    require(curl.connectInput(0, wind), "connect the ParticleWind into the ParticleNoise")
    param(curl, "pixelAmplitude").setValue(CURL_AMPLITUDE)
    param(curl, "pixelFrequency").set(CURL_FREQUENCY, CURL_FREQUENCY, CURL_FREQUENCY)
    require(end_a.connectInput(0, curl), "connect the ParticleNoise into the ParticleSolverEnd")
    param(end_a, "space").setValue(SOLVER_SPACE_2D)

    render_a = make("ParticleRender", 0, 1000)
    require(render_a.connectInput(0, end_a), "connect the ParticleSolverEnd into the ParticleRender")
    param(render_a, "space").setValue(RENDER_SPACE_2D)
    param(render_a, "blend").setValue(BLEND_ADDITIVE)
    param(render_a, "sizeMode").setValue(SIZE_MODE_PSCALE)
    param(render_a, "motionBlurSamples").setValue(MOTION_BLUR_SAMPLES)
    plate = make("Constant", 500, 900)
    param(plate, "color").set(*PLATE)
    title = make("Merge", 500, 1000)
    require(title.connectInput(0, plate), "connect the Constant into the title Merge's B input")
    require(title.connectInput(1, text), "connect the Text into the title Merge's A input")
    param(title, "mix").setValue(TEXT_MIX)
    comp = make("Merge", 200, 1100)
    require(comp.connectInput(0, title), "connect the title Merge into the Merge's B input")
    require(comp.connectInput(1, render_a), "connect the ParticleRender into the Merge's A input")
    stream_a = make("GeoToUSD", 400, 900)
    require(stream_a.connectInput(0, end_a), "connect the ParticleSolverEnd into the GeoToUSD")

    # Scene B: the fountain through a camera.
    grid = make("GeoPrimitive", 1500, 0)
    param(grid, "type").setValue(SHAPE_GRID)
    raise_grid = make("GeoTransform", 1500, 100)
    require(raise_grid.connectInput(0, grid), "connect the grid into the GeoTransform that raises it")
    param(raise_grid, "translate").set(0.0, GRID_HEIGHT, 0.0)

    begin_b, end_b, fountain = solver_block(1000, SHAPE_CUBE, raise_grid)
    require(fountain.getPluginID().endswith("ParticleEmit"), "createLoopPair builds a ParticleEmit for the grid (%s)"
            % fountain.getPluginID())
    param(fountain, "birthRate").setValue(BIRTH_RATE)
    param(fountain, "life").setValue(LIFE)
    param(fountain, "lifeVariance").setValue(LIFE_VARIANCE)
    param(fountain, "initialVelocity").set(*INITIAL_VELOCITY)
    param(fountain, "velocityVariance").set(*VELOCITY_VARIANCE)
    size_b = make("ParticleKernel", 1000, 400)
    require(size_b.connectInput(0, fountain), "connect the ParticleEmit into the ParticleKernel")
    param(size_b, "snippet").setValue("f@pscale = %g;" % FOUNTAIN_PSCALE)
    gravity = make("ParticleForce", 1000, 500)
    require(gravity.connectInput(0, size_b), "connect the ParticleKernel into the ParticleForce")
    param(gravity, "gravity").set(*GRAVITY)
    require(end_b.connectInput(0, gravity), "connect the ParticleForce into the ParticleSolverEnd")

    camera = make("USDCamera", 1400, 1000)
    param(camera, "translate").set(0.0, CAMERA_Y, NEAR_CAMERA_Z)
    render_b = make("ParticleRender", 1000, 1000)
    require(render_b.connectInput(0, end_b), "connect the ParticleSolverEnd into the ParticleRender")
    require(render_b.connectInput(2, camera), "connect the camera into the ParticleRender's Camera input")
    param(render_b, "space").setValue(RENDER_SPACE_3D)
    param(render_b, "sizeMode").setValue(SIZE_MODE_PSCALE)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(200, 1200)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    probe = make("USDWrite", 700, 900)
    counter = [0]

    def read_stage(frame):
        """Flattens the sparks' GeoToUSD at frame to a fresh .usda and opens it with pxr."""
        counter[0] += 1
        path = os.path.join(work_dir, "sparks%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, stream_a), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, frame, frame)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def points_prim(stage):
        for prim in stage.Traverse():
            if prim.IsA(UsdGeom.Points):
                return UsdGeom.Points(prim)
        return None

    # Reading rendered images.
    writers = []

    def write_image(node, frame, name):
        """Renders node at frame to work/name.pfm, or .png when no .pfm comes out; returns the path or None."""
        for ext in ("pfm", "png"):
            path = os.path.join(work_dir, "%s.%s" % (name, ext))
            if os.path.exists(path):
                os.remove(path)
            writer = app.createWriter(path)
            if writer is None:
                continue
            writer.setPosition(900, 1300)
            writers.append(writer)
            if not writer.connectInput(0, node):
                continue
            writer.getParam("filename").setValue(path)
            app.renderBlocking(writer, frame, frame)
            if os.path.isfile(path):
                report("NOTE %s -> %s" % (name, path))
                return path
        report("NOTE %s: no image was written (%s)" % (name, node.getPersistentMessage() or "no node message"))
        return None

    def read_pfm(path):
        """A float image from a .pfm, as (width, height, top-down rows of luminance, every GRID_STRIDE pixels)."""
        with open(path, "rb") as f:
            data = f.read()
        fields = []
        pos = 0
        while len(fields) < 4:
            while data[pos:pos + 1].isspace():
                pos += 1
            end = pos
            while not data[end:end + 1].isspace():
                end += 1
            fields.append(data[pos:end])
            pos = end + 1
        magic, w, h, scale = fields[0], int(fields[1]), int(fields[2]), float(fields[3])
        channels = 3 if magic == b"PF" else 1
        values = array("f")
        values.frombytes(data[pos:pos + 4 * w * h * channels])
        if (scale < 0) != (sys.byteorder == "little"):
            values.byteswap()
        rows = []
        for y in range(h - 1, -1, -1):
            if (h - 1 - y) % GRID_STRIDE:
                continue
            start = y * w * channels
            row = values[start:start + w * channels]
            if channels == 3:
                lum = [(a + b + c) / 3.0 for a, b, c in zip(row[0::3][::GRID_STRIDE], row[1::3][::GRID_STRIDE],
                                                           row[2::3][::GRID_STRIDE])]
            else:
                lum = list(row[::GRID_STRIDE])
            rows.append(lum)
        return w, h, rows

    def read_png(path):
        image = QImage(path)
        w, h = image.width(), image.height()
        rows = []
        for y in range(0, h, GRID_STRIDE):
            row = []
            for x in range(0, w, GRID_STRIDE):
                c = image.pixelColor(x, y)
                row.append((c.red() + c.green() + c.blue()) / (3.0 * 255.0))
            rows.append(row)
        return w, h, rows

    def read_grid(path):
        """(width, height, rows, exact): rows are top-down luminance sampled every GRID_STRIDE pixels."""
        if path.endswith(".pfm"):
            w, h, rows = read_pfm(path)
            return w, h, rows, True
        w, h, rows = read_png(path)
        return w, h, rows, False

    def region_energy(grid, x0, x1, y0, y1):
        """The summed luminance of the sampled pixels with x0 <= x < x1 and y0 <= y < y1 (top-down pixels)."""
        w, h, rows, _ = grid
        total = 0.0
        for r in range(max(0, y0 // GRID_STRIDE), min(len(rows), (y1 + GRID_STRIDE - 1) // GRID_STRIDE)):
            row = rows[r]
            c0 = max(0, x0 // GRID_STRIDE)
            c1 = min(len(row), (x1 + GRID_STRIDE - 1) // GRID_STRIDE)
            if c1 > c0:
                total += sum(row[c0:c1])
        return total

    def energy(grid):
        return region_energy(grid, 0, grid[0], 0, grid[1])

    def lit_cells(grid):
        return sum(1 for row in grid[2] for v in row if v > LIT_MIN)

    def changed_cells(a, b):
        return sum(1 for ra, rb in zip(a[2], b[2]) for x, y in zip(ra, rb) if abs(x - y) > LIT_MIN)

    def text_box(path):
        """The box (x0, y0, x1, y1), top-down pixels (GRID_STRIDE resolution), of the written Text's visible pixels.

        A .pfm carries no alpha, so visible is a luminance above TEXT_VISIBLE; None when nothing is.
        """
        w, h, rows, _ = read_grid(path)
        cells = [(c * GRID_STRIDE, r * GRID_STRIDE) for r, row in enumerate(rows) for c, v in enumerate(row)
                 if v > TEXT_VISIBLE]
        if not cells:
            return None
        return (min(x for x, _ in cells), min(y for _, y in cells), max(x for x, _ in cells), max(y for _, y in cells))

    # Viewer helpers.
    def visible_viewer():
        views = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return hold(views[0]) if views else None

    def show(node, frame):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getLabel())
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame, POLL_TIMEOUT_S)
        check(ok, "the timeline reaches frame %d" % frame)
        yield ("sleep", SETTLE_MS)

    def set_zoom(label):
        """Picks label ("Fit", "100%"...) in the viewer's zoom menu."""
        for combo in widgets_of("ComboBox"):
            try:
                if not combo.isVisible() or "Zoom:" not in (combo.toolTip() or ""):
                    continue
                items = [str(i).strip() for i in (combo.property("natronItems") or [])]
            except RuntimeError:
                continue
            if label in items:
                hold(combo)
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, items.index(label)))
                QApplication.processEvents()
                return True
            return check(False, "the zoom menu offers %s (%r)" % (label, items))
        return check(False, "found the viewer's zoom menu")

    def enlarge_view_pane():
        """Gives the viewer's pane nearly all of the window; returns the splitter sizes to restore."""
        v = visible_viewer()
        win = v.window()
        win.resize(1920, 1080)
        QApplication.processEvents()
        saved = []
        child = v
        while child is not None and child is not win:
            parent = child.parentWidget()
            if isinstance(parent, QSplitter):
                index = parent.indexOf(child)
                saved.append((parent, parent.sizes()))
                parent.setSizes([4000 if i == index else 1 for i in range(parent.count())])
            child = parent
        QApplication.processEvents()
        return saved

    def restore_panes(saved):
        for splitter, sizes in saved:
            splitter.setSizes(sizes)
        QApplication.processEvents()

    def lit_box(grid, box):
        """The box (x0, y0, x1, y1), top-down pixels, holding box and all but the outermost lit samples of grid."""
        w, h, rows, _ = grid
        xs = sorted(c * GRID_STRIDE for row in rows for c, v in enumerate(row) if v > LIT_MIN)
        ys = sorted(r * GRID_STRIDE for r, row in enumerate(rows) for v in row if v > LIT_MIN)
        x0, y0, x1, y1 = box
        if xs:
            cut = int(len(xs) * FRAME_QUANTILE)
            x0, x1 = min(x0, xs[cut]), max(x1, xs[len(xs) - 1 - cut])
            y0, y1 = min(y0, ys[cut]), max(y1, ys[len(ys) - 1 - cut])
        return (max(0, x0 - MARGIN_PX), max(0, y0 - MARGIN_PX), min(w, x1 + MARGIN_PX), min(h, y1 + MARGIN_PX))

    def zoom_onto(size, box):
        """Zooms the fitted viewer about the format's centre until box (top-down pixels) fills most of it."""
        gl = visible_viewer()
        if gl is None or gl.metaObject().indexOfMethod("zoomSlot(int)") < 0:
            report("NOTE could not zoom the viewer: no zoomSlot(int) slot found; the shot stays fit")
            return
        w, h = size
        half_w = max(abs(box[0] - w / 2.0), abs(box[2] - w / 2.0), 1.0)
        half_h = max(abs(box[1] - h / 2.0), abs(box[3] - h / 2.0), 1.0)
        factor = FRAME_FILL * min(gl.width() / (2.0 * half_w), gl.height() / (2.0 * half_h))
        percent = max(1, int(factor * 100.0))
        report("NOTE framing %r of %dx%d at %d%%" % (box, w, h, percent))
        QMetaObject.invokeMethod(gl, "zoomSlot", Q_ARG(int, percent))
        QApplication.processEvents()

    def framed_shot(node, frame, name, size=None, box=None):
        yield from show(node, frame)
        ok = yield ("until", lambda: visible_viewer() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        saved = enlarge_view_pane()
        yield ("sleep", SETTLE_MS)
        set_zoom("Fit")
        yield ("sleep", SETTLE_MS)
        if box is not None:
            zoom_onto(size, box)
            yield ("sleep", SETTLE_MS)
        shot(name)
        restore_panes(saved)

    def steps():
        section("pair")
        for begin, end in ((begin_a, end_a), (begin_b, end_b)):
            check(begin.getPluginID() == BEGIN_ID and end.getPluginID() == END_ID,
                  "createLoopPair(%r) gives [%s, %s] (got %s, %s)" % (PAIR_KIND, BEGIN_ID, END_ID,
                                                                  begin.getPluginID(), end.getPluginID()))
        check(built_space_a == SOLVER_SPACE_2D,
              "createLoopPair from the Text sets the ParticleSolverEnd's Space to 2D (%r)" % (built_space_a,))

        section("sparks, stage")
        stage = read_stage(SPARK_FRAME)
        require(stage is not None, "the sparks' GeoToUSD flattens to a stage at frame %d" % SPARK_FRAME)
        points = points_prim(stage)
        require(points is not None, "the stage at frame %d has a Points prim" % SPARK_FRAME)
        positions = points.GetPointsAttr().Get(Usd.TimeCode(SPARK_FRAME)) or []
        report("NOTE frame %d: %d spark particles" % (SPARK_FRAME, len(positions)))
        check(len(positions) > 0, "frame %d: particles exist (%d)" % (SPARK_FRAME, len(positions)))
        check(all(abs(p[2]) < 1e-6 for p in positions), "frame %d: every particle has z == 0 (2D mode)" % SPARK_FRAME)
        check(any(abs(p[0]) > 1.0 or abs(p[1]) > 1.0 for p in positions),
              "frame %d: the particles' P is in pixels, not unit lengths" % SPARK_FRAME)

        section("sparks, image")
        text_path = write_image(text, SPARK_FRAME, "text")
        require(text_path is not None, "the Text rendered an image")
        box = text_box(text_path)
        require(box is not None, "the Text image has visible pixels")
        x0, y0, x1, y1 = box
        report("NOTE text box (top-down pixels): %r" % (box,))
        param(render_a, "motionBlurSamples").setValue(1)
        sharp_path = write_image(render_a, SPARK_FRAME, "sparks-sharp")
        require(sharp_path is not None, "the ParticleRender with no motion blur rendered an image")
        sharp = read_grid(sharp_path)
        exact = sharp[3]
        text_grid = read_grid(text_path)
        check(sharp[0] == text_grid[0] and sharp[1] == text_grid[1],
              "the render is the Text's size (%dx%d against %dx%d)" % (sharp[0], sharp[1], text_grid[0],
                                                                       text_grid[1]))
        total = energy(sharp)
        report("NOTE sparks total energy %.1f (%s)" % (total, "float" if exact else "8-bit"))
        check(total > 0.0, "the sparks image has energy")
        if total > 0.0:
            w, h = sharp[0], sharp[1]
            inside = region_energy(sharp, x0 - MARGIN_PX, x1 + MARGIN_PX, y0 - MARGIN_PX, y1 + MARGIN_PX) / total
            right = region_energy(sharp, x1 + MARGIN_PX, w, 0, h) / total
            above = region_energy(sharp, 0, w, 0, y0 - MARGIN_PX) / total
            report("NOTE energy shares: on the text %.3f, right of it %.3f, above it %.3f" % (inside, right, above))
            check(inside >= MIN_TEXT_SHARE, "energy where the text was (%.1f%% of the total)" % (inside * 100.0))
            check(right >= MIN_REGION_SHARE, "energy beyond the text in the wind direction (%.1f%%)" % (right * 100.0))
            check(above >= MIN_REGION_SHARE, "energy above the text from the lift (%.1f%%)" % (above * 100.0))

        section("sparks, motion blur")
        param(render_a, "motionBlurSamples").setValue(MOTION_BLUR_SAMPLES)
        blurred_path = write_image(render_a, SPARK_FRAME, "sparks-blurred")
        require(blurred_path is not None, "the ParticleRender with motion blur rendered an image")
        blurred = read_grid(blurred_path)
        check(blurred[0] == sharp[0] and blurred[1] == sharp[1], "the blurred render has the same size")
        changed = changed_cells(sharp, blurred)
        check(changed >= MIN_CHANGED_CELLS, "motion blur changes the image (%d sampled pixels differ)" % changed)
        if total > 0.0:
            tolerance = ENERGY_TOLERANCE if exact else ENERGY_TOLERANCE_8BIT
            drift = abs(energy(blurred) - total) / total
            check(drift <= tolerance, "motion blur keeps the total energy (%.1f%% change, %.0f%% allowed)"
                  % (drift * 100.0, tolerance * 100.0))
        yield from framed_shot(comp, SPARK_FRAME, "m412-sparks-frame24.png", (blurred[0], blurred[1]),
                               lit_box(blurred, box))

        section("fountain")
        near_path = write_image(render_b, FOUNTAIN_FRAME, "fountain-near")
        require(near_path is not None, "the fountain rendered an image through the camera")
        near = read_grid(near_path)
        near_lit = lit_cells(near)
        near_total = energy(near)
        report("NOTE fountain near: %d lit samples, energy %.1f" % (near_lit, near_total))
        check(near_lit > 0, "the fountain's image has particles (%d lit samples)" % near_lit)
        if near_total > 0.0:
            w, h = near[0], near[1]
            centre = region_energy(near, w // 4, w - w // 4, h // 4, h - h // 4) / near_total
            check(centre >= MIN_CENTRE_SHARE, "particles sit in the frame's centre region (%.0f%% of the energy)"
                  % (centre * 100.0))
        yield from framed_shot(render_b, FOUNTAIN_FRAME, "m412-fountain-camera.png")
        param(camera, "translate").set(0.0, CAMERA_Y, FAR_CAMERA_Z)
        far_path = write_image(render_b, FOUNTAIN_FRAME, "fountain-far")
        require(far_path is not None, "the fountain rendered an image from the farther camera")
        far = read_grid(far_path)
        far_lit = lit_cells(far)
        report("NOTE fountain far: %d lit samples" % far_lit)
        check(far_lit > 0, "the farther camera still sees particles (%d lit samples)" % far_lit)
        check(far_lit <= near_lit * CAMERA_AREA_RATIO_MAX,
              "moving the camera from z %g to %g reduces the covered area (%d to %d lit samples)"
              % (NEAR_CAMERA_Z, FAR_CAMERA_Z, near_lit, far_lit))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
