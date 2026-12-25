"""A torch through Fluid2D and Fluid2DShade: a source moving right drags fuel, heat and smoke along
through a synthetic forward vector layer, burns into flame, and a moving collider with its own
vector layer sweeps the smoke. The viewer is compared from a screen grab, so values are 8-bit and
only shapes, positions and relative amounts are checked.

Scene: Radial (moving disc) + Constant vector -> ShuffleCopy (forward layer) -> Fluid2D Source;
Radial (moving disc) + Constant vector -> ShuffleCopy (forward layer) -> Fluid2D Collision;
Fluid2D -> Fluid2DShade -> Viewer. A Constant calibrates how format pixels map to the screen.
Screenshots: m411-fluid2d-fire-f24.png, m411-fluid2d-fire-f48.png, m411-fluid2dshade-panel.png.
"""
import os
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_TIMEOUT_S = 120.0
WATCHDOG_S = 1500
SETTLE_POLL_MS = 500
PANEL_SETTLE_MS = 500
LAST_FRAME = 48
FLAME_FRAME = 24
EARLY_FRAME = 12
LATE_FRAME = 36
FORMAT_NAME = "2K_DCP"
FORMAT_WIDTH = 2048
FORMAT_HEIGHT = 1080
RESOLUTION_SCALE = 0.25
LIT_LEVEL = 24
SAMPLE_STEP = 2
CALIBRATION_FRACTION = 0.3
ASPECT_TOLERANCE = 0.05
BORDER_INSET_PX = 6

# The torch: a soft disc whose bottom-left corner moves TORCH_SPEED format pixels right per frame.
TORCH_SIZE = 160
TORCH_LEFT = 320
TORCH_BOTTOM = 40
TORCH_SPEED = 8.0
TORCH_SOFTNESS = 40.0
# The collider: a hard disc crossing the plume above the torch, faster than the torch.
COLLIDER_SIZE = 160
COLLIDER_LEFT = 180
COLLIDER_BOTTOM = 340
COLLIDER_SPEED = 12.0

# A mean luma this far above the empty corner counts as lit; R must exceed B by this on the 0..255 scale for flame colour.
LUMA_MARGIN = 8.0
EMISSION_MARGIN = 12
# The soft disc's alpha is also the smoke source; at full strength the white smoke covers the blackbody
# flame and washes it to pale pink, so the smoke is thinned until the flame colour shows through.
DENSITY_SOURCE_SCALE = 0.3
# Thinned smoke is dimmer in proportion, so the smoke above the torch needs a smaller lead over the empty corner than the flame does.
SMOKE_LUMA_MARGIN = 3.0
EMISSION_MIN_SAMPLES = 8
# Of the torch's format-pixel travel between the early and late frame, the share the centroid of the
# density beside the torch must follow. Higher up the plume trails behind the torch and the collider
# stirs it, so only the rows the torch covers are measured. Smoke emitted before the torch moved lingers
# in those rows and pulls the centroid back, so the bar is set at 0.35, which still demands a clear follow.
CENTROID_FOLLOW_FRACTION = 0.35
TRAIL_TOP = TORCH_BOTTOM + TORCH_SIZE + 40
# The mean luma, on the 0..255 scale, by which the collider's rows must differ with and without its velocity.
COLLIDER_EFFECT_MARGIN = 1.0
EMPTY_CORNER = (1700, 800, 2000, 1040)

READABLE = re.compile(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])")

FLUID_KNOBS = [
    "densityChannel", "densitySourceMode", "densitySourceScale",
    "temperatureChannel", "temperatureSourceMode", "temperatureSourceScale",
    "fuelChannel", "fuelSourceMode", "fuelSourceScale", "sourceVelocityLayer", "sourceVelocityScale",
    "ignitionTemperature", "burnRate", "flameLifetime", "heatOutput", "smokeOutput", "expansion",
    "velocityMode", "velocityScale", "vectorUnits", "colliderVelocityLayer", "forceLayer", "forceScale",
]
SHADE_KNOBS = [
    "absorption", "scatterColor", "emissionMode", "colorSource", "colorSourceLow", "colorSourceHigh",
    "minTemperature", "maxTemperature", "physical", "ramp", "intensity",
]
FLUID_GROUPS = ["Source", "Fire", "Velocity", "Solver", "Time"]

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, report, require, section, shot

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in held):
            held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return hold(p)

    def find_option(choice, *names):
        wanted = [n.lower().replace(" ", "") for n in names]
        for i in range(choice.getNumOptions()):
            if choice.getOption(i).lower().replace(" ", "") in wanted:
                return i
        return -1

    def choose(node, name, *option_names):
        choice = param(node, name)
        index = find_option(choice, *option_names)
        require(index >= 0, "%s's %s menu has %s" % (node.getScriptName(), name, option_names[0]))
        choice.setValue(index)
        return choice

    def connect(node, input_nb, source):
        require(node.connectInput(input_nb, source),
                "connect %s input %d to %s" % (node.getScriptName(), input_nb, source.getScriptName()))

    def disc(x, y, left, bottom, size, softness, speed):
        """A Radial disc whose bottom-left corner is keyed on every frame, moving speed pixels right per frame."""
        radial = make("Radial", x, y)
        extent = param(radial, "extent")
        size_index = find_option(extent, "size")
        require(size_index >= 0, "the Radial's extent menu has a Size entry")
        extent.setValue(size_index)
        param(radial, "size").set(float(size), float(size))
        param(radial, "softness").setValue(softness)
        corner = param(radial, "bottomLeft")
        require(hasattr(corner, "setValueAtTime"), "%s's bottomLeft can be keyed" % radial.getScriptName())
        for frame in range(1, LAST_FRAME + 1):
            corner.setValueAtTime(left + speed * (frame - 1), frame, 0)
            corner.setValueAtTime(float(bottom), frame, 1)
        return radial

    def with_vector(colour_node, vx, x, y):
        """colour_node's colour plus a forward layer holding the constant vector (vx, 0) pixels per frame."""
        vector = make("Constant", x + 150, y - 100)
        param(vector, "color").set(vx, 0.0, 0.0, 1.0)
        shuffle = make("ShuffleCopy", x, y)
        connect(shuffle, 0, colour_node)
        connect(shuffle, 1, vector)
        out1 = param(shuffle, "out1")
        out1.setLayer("forward")
        param(shuffle, "in1").setLayer("rgba")
        param(shuffle, "in2").setLayer("rgba")
        param(shuffle, "out2").setLayer("rgba")
        mapping = param(shuffle, "mapping")
        mapping.connect("in1.#0", "out1.#0")
        mapping.connect("in1.#1", "out1.#1")
        for c in range(4):
            mapping.connect("in2.#%d" % c, "out2.#%d" % c)
        require(out1.getLayer() == "forward", "%s writes the forward layer (%r)" % (shuffle.getScriptName(), out1.getLayer()))
        return shuffle

    def viewer_widget():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return hold(found[0]) if found else None

    def main_gui():
        found = [w for w in gt.widgets_of("Gui") if w.isVisible()]
        return hold(found[0]) if found else None

    def graph_view():
        found = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return hold(found[0]) if found else None

    def activate_main_window():
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
            gui.raise_()
        QApplication.processEvents()

    def widget_texts(root):
        """The visible text of every widget under root, without trailing colons."""
        found = set()
        for w in root.findChildren(QWidget):
            try:
                if w.isVisible() and hasattr(w, "text"):
                    text = w.text()
                    if isinstance(text, str):
                        found.add(text.strip().rstrip(":"))
            except RuntimeError:
                continue
        return found

    def node_panel(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if panel.isVisible() and label in widget_texts(panel) | {panel.windowTitle() or ""}:
                return hold(panel)
        return None

    def open_panel(node):
        """Steps that open node's settings panel on its own, retrying once; returns whether it opened."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            activate_main_window()
            app.selectNode(node, True)
            QApplication.processEvents()
            view = graph_view()
            if view is not None:
                QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: node_panel(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def grab():
        """The viewer's pixels as seen on screen; a widget grab of the GL viewer can come out blank."""
        QApplication.processEvents()
        w = viewer_widget()
        if w is None:
            return None
        origin = w.mapToGlobal(w.rect().topLeft())
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        return screen.copy(QRect(origin.x(), origin.y(), w.width(), w.height())).toImage()

    def luma_grid(img):
        rows = []
        for y in range(0, img.height(), SAMPLE_STEP):
            row = []
            for x in range(0, img.width(), SAMPLE_STEP):
                c = img.pixelColor(x, y)
                row.append((c.red() + c.green() + c.blue()) / 3.0)
            rows.append(row)
        return rows

    def mean_difference(a, b):
        if len(a) != len(b) or not a or len(a[0]) != len(b[0]):
            return None
        total = 0.0
        n = 0
        for ra, rb in zip(a, b):
            for x, y in zip(ra, rb):
                total += abs(x - y)
                n += 1
        return total / max(n, 1)

    screen_rect = [None]

    def calibrate(grid):
        """Finds the format's rectangle in the viewer's widget pixels from a grab of a format-sized grey
        picture and returns (left, top, width, height), or None."""
        rows = [sum(1 for v in row if v > LIT_LEVEL) for row in grid]
        if not rows or max(rows) == 0:
            return None
        columns = [sum(1 for row in grid if row[i] > LIT_LEVEL) for i in range(len(grid[0]))]
        row_ids = [j for j, n in enumerate(rows) if n >= CALIBRATION_FRACTION * max(rows)]
        column_ids = [i for i, n in enumerate(columns) if n >= CALIBRATION_FRACTION * max(columns)]
        if not row_ids or not column_ids:
            return None
        left, right = column_ids[0] * SAMPLE_STEP, (column_ids[-1] + 1) * SAMPLE_STEP
        top, bottom = row_ids[0] * SAMPLE_STEP, (row_ids[-1] + 1) * SAMPLE_STEP
        return left, top, right - left, bottom - top

    def region(img, fx0, fy0, fx1, fy1):
        """Screen pixel boxes (x0, y0, x1, y1) for a box in format pixels (y up), clipped inside the format's border."""
        left, top, width, height = screen_rect[0]
        sx = width / float(FORMAT_WIDTH)
        sy = height / float(FORMAT_HEIGHT)
        x0 = max(left + BORDER_INSET_PX, int(left + fx0 * sx))
        x1 = min(left + width - BORDER_INSET_PX, int(left + fx1 * sx))
        y0 = max(top + BORDER_INSET_PX, int(top + (FORMAT_HEIGHT - fy1) * sy))
        y1 = min(top + height - BORDER_INSET_PX, int(top + (FORMAT_HEIGHT - fy0) * sy))
        return x0, y0, x1, y1

    def box_stats(img, fx0, fy0, fx1, fy1):
        """(mean luma, samples with R above B by EMISSION_MARGIN, sample count) over a box in format pixels."""
        x0, y0, x1, y1 = region(img, fx0, fy0, fx1, fy1)
        total = 0.0
        warm = 0
        n = 0
        for y in range(y0, y1, SAMPLE_STEP):
            for x in range(x0, x1, SAMPLE_STEP):
                c = img.pixelColor(x, y)
                total += (c.red() + c.green() + c.blue()) / 3.0
                if c.red() - c.blue() > EMISSION_MARGIN:
                    warm += 1
                n += 1
        return (total / n if n else 0.0), warm, n

    def density_centroid_x(img, fy0=0, fy1=FORMAT_HEIGHT):
        """The luma-weighted centroid column, in format pixels, of the lit samples inside the format
        between format rows fy0 and fy1."""
        left, top, width, height = screen_rect[0]
        x0, y0, x1, y1 = region(img, 0, fy0, FORMAT_WIDTH, fy1)
        weight = 0.0
        moment = 0.0
        for y in range(y0, y1, SAMPLE_STEP):
            for x in range(x0, x1, SAMPLE_STEP):
                c = img.pixelColor(x, y)
                v = (c.red() + c.green() + c.blue()) / 3.0
                if v > LIT_LEVEL:
                    weight += v
                    moment += v * x
        if weight <= 0.0:
            return None
        return (moment / weight - left) * FORMAT_WIDTH / float(width)

    def fluid_status():
        """The Status cell of the Fluid2D's row in the Progress panel, or None without a row."""
        label = fluid.getLabel()
        for panel in gt.widgets_of("ProgressPanel"):
            for view in panel.findChildren(QWidget):
                try:
                    if gt.class_name(view) != "TableView":
                        continue
                    model = view.model()
                    for row in range(model.rowCount()):
                        if model.index(row, 0).data() == label:
                            return model.index(row, 2).data()
                except RuntimeError:
                    continue
        return None

    def fluid_busy():
        return fluid_status() in ("Running", "Queued")

    def settled_image(ready, before=None):
        """Steps that wait until two grabs half a second apart agree (the viewer has stopped changing),
        no simulation is running at either grab, ready(grid) holds and, given a before grid, the picture
        differs from it; returns the image, or None on a timeout.
        The viewer keeps drawing its last picture while the simulation runs, so a picture that is
        merely stable can be the previous node's or frame's."""
        deadline = time.time() + SETTLE_TIMEOUT_S
        previous = None
        previous_idle = False
        grid = None
        while time.time() < deadline:
            yield ("sleep", SETTLE_POLL_MS)
            idle = not fluid_busy()
            img = grab()
            if img is None:
                previous = None
                continue
            grid = luma_grid(img)
            changed = before is None or (mean_difference(before, grid) or 0.0) > 0.0
            if (previous is not None and previous_idle and idle and changed
                    and mean_difference(previous, grid) == 0.0 and ready(grid)):
                return img
            previous = grid
            previous_idle = idle
        report("NOTE the viewer did not settle: Fluid2D task %r, changed from before %r, ready %r"
               % (fluid_status(), grid is not None and (before is None or (mean_difference(before, grid) or 0.0) > 0.0),
                  grid is not None and bool(ready(grid))))
        return None

    def current_grid():
        img = grab()
        return luma_grid(img) if img is not None else None

    def grid_box_mean(grid, fx0, fy0, fx1, fy1):
        """The mean luma of a luma_grid() over a box in format pixels."""
        x0, y0, x1, y1 = region(None, fx0, fy0, fx1, fy1)
        values = [grid[j][i] for j in range(y0 // SAMPLE_STEP, (y1 + SAMPLE_STEP - 1) // SAMPLE_STEP)
                  for i in range(x0 // SAMPLE_STEP, (x1 + SAMPLE_STEP - 1) // SAMPLE_STEP)]
        return sum(values) / len(values) if values else 0.0

    def band_difference(a, b, fy0, fy1):
        """The mean absolute luma difference of two images over format rows fy0 to fy1."""
        x0, y0, x1, y1 = region(None, 0, fy0, FORMAT_WIDTH, fy1)
        total = 0.0
        n = 0
        for y in range(y0, y1, SAMPLE_STEP):
            for x in range(x0, x1, SAMPLE_STEP):
                ca = a.pixelColor(x, y)
                cb = b.pixelColor(x, y)
                total += abs((ca.red() + ca.green() + ca.blue()) - (cb.red() + cb.green() + cb.blue())) / 3.0
                n += 1
        return total / n if n else 0.0

    def flame_ready(grid):
        """The flame layer has nothing in the empty corner; the grey calibration picture still on
        screen while the simulation starts lights it."""
        return grid_box_mean(grid, *EMPTY_CORNER) <= LIT_LEVEL and lit_inside(grid) > 0

    def lit_inside(grid):
        left, top, width, height = screen_rect[0]
        n = 0
        for j in range(top // SAMPLE_STEP + BORDER_INSET_PX, (top + height) // SAMPLE_STEP - BORDER_INSET_PX):
            for i in range(left // SAMPLE_STEP + BORDER_INSET_PX, (left + width) // SAMPLE_STEP - BORDER_INSET_PX):
                if grid[j][i] > LIT_LEVEL:
                    n += 1
        return n

    def show_frame(py_viewer, frame, ready, before):
        """Steps that seek to frame and wait for a settled picture other than before (the grid on
        screen before the change that should alter it)."""
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame, POLL_TIMEOUT_S)
        check(ok, "the timeline is at frame %d" % frame)
        img = yield from settled_image(ready, before)
        return img

    def readable(script_name):
        return " ".join(w[:1].upper() + w[1:] for w in READABLE.split(script_name))

    def check_labels(node, names):
        wrong = []
        for name in names:
            p = param(node, name)
            if p.getLabel() != readable(name):
                wrong.append("%s=%r" % (name, p.getLabel()))
        check(not wrong, "%s's controls are labelled with their script names in readable form (%s)"
              % (node.getScriptName(), ", ".join(wrong) or "all %d" % len(names)))

    def torch_box(frame, fx_margin, fy0, fy1):
        centre = TORCH_LEFT + TORCH_SPEED * (frame - 1) + TORCH_SIZE / 2.0
        return centre - fx_margin, fy0, centre + fx_margin, fy1

    NatronEngine.natron.getSettings().getParam("autoProxyScrubbing").setValue(False)
    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    torch = disc(0, 0, TORCH_LEFT, TORCH_BOTTOM, TORCH_SIZE, TORCH_SOFTNESS, TORCH_SPEED)
    torch_source = with_vector(torch, TORCH_SPEED, 0, 120)
    collider = disc(500, 0, COLLIDER_LEFT, COLLIDER_BOTTOM, COLLIDER_SIZE, 0.0, COLLIDER_SPEED)
    collider_source = with_vector(collider, COLLIDER_SPEED, 500, 120)

    fluid = make("Fluid2D", 0, 300)
    connect(fluid, 0, torch_source)
    connect(fluid, 2, collider_source)
    choose(fluid, "NatronParamFormatChoice", FORMAT_NAME)
    param(fluid, "resolutionScale").setValue(RESOLUTION_SCALE)
    choose(fluid, "boundary", "closed")
    choose(fluid, "fuelChannel", "alpha")
    param(fluid, "sourceVelocityLayer").setLayer("forward")
    param(fluid, "colliderVelocityLayer").setLayer("forward")
    param(fluid, "densitySourceScale").setValue(DENSITY_SOURCE_SCALE)

    shade = make("Fluid2DShade", 0, 450)
    connect(shade, 0, fluid)

    calibration = make("Constant", 300, 300)
    param(calibration, "color").set(0.5, 0.5, 0.5, 1.0)
    # The project format is not the fluid's, and the grey must cover the rectangle the fluid renders into.
    choose(calibration, "extent", "format")
    choose(calibration, "NatronParamFormatChoice", FORMAT_NAME)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 600)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def show(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())

    def steps():
        section("graph")
        check(fluid.getPluginID() == "Fluid2D", "the node is a Fluid2D (%s)" % fluid.getPluginID())
        check(shade.getPluginID() == "Fluid2DShade", "the shading node is a Fluid2DShade (%s)" % shade.getPluginID())
        check(param(fluid, "fuelChannel").get() == find_option(param(fluid, "fuelChannel"), "alpha"),
              "the Fuel Channel is Alpha")
        check(param(fluid, "sourceVelocityLayer").getLayer() == "forward", "the Source Velocity Layer is forward")
        check(param(fluid, "colliderVelocityLayer").getLayer() == "forward", "the Collider Velocity Layer is forward")
        check_labels(fluid, FLUID_KNOBS)
        check_labels(shade, SHADE_KNOBS)

        section("calibration")
        show(calibration)
        ok = yield ("until", lambda: viewer_widget() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        calibration_image = yield from settled_image(lambda grid: any(v > LIT_LEVEL for row in grid for v in row))
        require(calibration_image is not None, "the viewer shows the grey format")
        screen_rect[0] = calibrate(luma_grid(calibration_image))
        require(screen_rect[0] is not None, "the format's rectangle is found on screen")
        left, top, width, height = screen_rect[0]
        report("NOTE the format occupies %d x %d screen px at (%d, %d)" % (width, height, left, top))
        aspect = width / float(height)
        wanted = FORMAT_WIDTH / float(FORMAT_HEIGHT)
        require(abs(aspect - wanted) <= ASPECT_TOLERANCE * wanted,
                "the found rectangle has the format's aspect ratio (%.3f against %.3f)" % (aspect, wanted))

        section("flame")
        before = luma_grid(calibration_image)
        show(fluid)
        viewer.getParam("layer").setLayer("flame")
        flame_image = yield from show_frame(py_viewer, FLAME_FRAME, flame_ready, before)
        check(flame_image is not None, "the viewer settles on the flame layer at frame %d" % FLAME_FRAME)
        if flame_image is not None:
            near, _, _ = box_stats(flame_image, *torch_box(FLAME_FRAME, 200, TORCH_BOTTOM, TORCH_BOTTOM + 300))
            corner, _, _ = box_stats(flame_image, *EMPTY_CORNER)
            report("NOTE flame layer at frame %d: mean luma %.1f near the torch, %.1f in the empty corner"
                   % (FLAME_FRAME, near, corner))
            check(near > corner + LUMA_MARGIN,
                  "the flame layer is non-zero near the source at frame %d (%.1f against %.1f)" % (FLAME_FRAME, near, corner))
        viewer.getParam("layer").setLayer("rgba")

        section("shaded")
        before = luma_grid(flame_image) if flame_image is not None else current_grid()
        show(shade)
        ok = yield ("until", lambda: viewer_widget() is not None, STARTUP_TIMEOUT_S)
        img = yield from settled_image(lit_inside, before)
        check(img is not None, "the viewer settles on the shaded fluid at frame %d after the switch" % FLAME_FRAME)
        if img is not None:
            before = luma_grid(img)
        images = {}
        for frame in (EARLY_FRAME, FLAME_FRAME, LATE_FRAME, LAST_FRAME):
            img = yield from show_frame(py_viewer, frame, lit_inside, before)
            check(img is not None, "the viewer settles on the shaded fluid at frame %d" % frame)
            if img is None:
                before = current_grid()
                continue
            images[frame] = img
            before = luma_grid(img)
            if frame in (FLAME_FRAME, LAST_FRAME):
                shot("m411-fluid2d-fire-f%d.png" % frame)
        require(FLAME_FRAME in images and EARLY_FRAME in images and LATE_FRAME in images and LAST_FRAME in images,
                "frames %d, %d, %d and %d were captured" % (EARLY_FRAME, FLAME_FRAME, LATE_FRAME, LAST_FRAME))
        check(not gt.node_error(fluid), "the Fluid2D shows no error (%r)" % gt.node_error(fluid))
        check(not gt.node_error(shade), "the Fluid2DShade shows no error (%r)" % gt.node_error(shade))

        section("smoke and emission")
        img = images[FLAME_FRAME]
        corner, _, _ = box_stats(img, *EMPTY_CORNER)
        above, _, _ = box_stats(img, *torch_box(FLAME_FRAME, 250, TORCH_BOTTOM + 260, TORCH_BOTTOM + 700))
        report("NOTE shaded frame %d: mean luma %.1f above the torch, %.1f in the empty corner" % (FLAME_FRAME, above, corner))
        check(above > corner + SMOKE_LUMA_MARGIN,
              "the shaded output has smoke above the source at frame %d (%.1f against %.1f)" % (FLAME_FRAME, above, corner))
        _, warm, n = box_stats(img, *torch_box(FLAME_FRAME, 200, TORCH_BOTTOM, TORCH_BOTTOM + 300))
        report("NOTE shaded frame %d: %d of %d samples near the torch have R above B by %d" % (FLAME_FRAME, warm, n, EMISSION_MARGIN))
        check(warm >= EMISSION_MIN_SAMPLES,
              "the flame region emits warm light, R above B (%d samples)" % warm)
        _, warm_corner, _ = box_stats(img, *EMPTY_CORNER)
        check(warm > warm_corner, "the flame region is warmer than the empty corner (%d against %d samples)" % (warm, warm_corner))

        section("trail")
        early = density_centroid_x(images[EARLY_FRAME], 0, TRAIL_TOP)
        late = density_centroid_x(images[LATE_FRAME], 0, TRAIL_TOP)
        check(early is not None and late is not None, "frames %d and %d show density beside the torch" % (EARLY_FRAME, LATE_FRAME))
        if early is not None and late is not None:
            travel = TORCH_SPEED * (LATE_FRAME - EARLY_FRAME)
            shift = late - early
            report("NOTE density centroid column below format row %d: %.0f at frame %d, %.0f at frame %d (torch travel %.0f format px)"
                   % (TRAIL_TOP, early, EARLY_FRAME, late, LATE_FRAME, travel))
            check(shift >= CENTROID_FOLLOW_FRACTION * travel,
                  "the density's centroid follows the source's motion to the right (%.0f format px of %.0f)" % (shift, travel))

        section("collider")
        # A body moving through a fluid sends it round its sides rather than piling it up ahead, and
        # the plume trails behind the torch, so the smoke is compared with the collider's walls held
        # still instead of between its sides. Held still, the disc deletes the smoke it moves onto and
        # leaves its wake behind; moving, its walls carry the smoke along.
        band = (COLLIDER_BOTTOM, COLLIDER_BOTTOM + COLLIDER_SIZE)
        moving = images[LATE_FRAME]
        moving_x = density_centroid_x(moving, *band)
        before = current_grid()
        param(fluid, "colliderVelocityLayer").setLayer("")
        still = yield from show_frame(py_viewer, LATE_FRAME, lit_inside, before)
        check(still is not None, "the viewer settles at frame %d with the collider held still" % LATE_FRAME)
        if still is not None:
            difference = band_difference(moving, still, *band)
            report("NOTE the collider's rows at frame %d differ by %.1f mean luma with and without its velocity"
                   % (LATE_FRAME, difference))
            check(difference > COLLIDER_EFFECT_MARGIN,
                  "the collider's velocity changes the smoke around it (%.1f mean luma)" % difference)
            still_x = density_centroid_x(still, *band)
            report("NOTE smoke centroid column in the collider's rows: %r moving, %r held still" % (moving_x, still_x))
            check(moving_x is not None and still_x is not None and moving_x > still_x,
                  "the collider's velocity carries the smoke in its rows along its motion (%r against %r held still)"
                  % (moving_x, still_x))
        param(fluid, "colliderVelocityLayer").setLayer("forward")

        section("panels")
        ok = yield from open_panel(fluid)
        check(ok, "the Fluid2D panel opens")
        yield ("sleep", PANEL_SETTLE_MS)
        panel = node_panel(fluid)
        if panel is not None:
            texts = widget_texts(panel)
            missing = [readable(n) for n in FLUID_KNOBS if readable(n) not in texts]
            check(not missing, "the Fluid2D panel shows the Fire, Sourcing and Forces controls (missing: %s)" % (", ".join(missing) or "none"))
            absent = [g for g in FLUID_GROUPS if g not in texts]
            check(not absent, "the Fluid2D panel shows its groups (missing: %s)" % (", ".join(absent) or "none"))
        gt.close_all_panels()
        yield ("sleep", 300)

        ok = yield from open_panel(shade)
        check(ok, "the Fluid2DShade panel opens")
        yield ("sleep", PANEL_SETTLE_MS)
        panel = node_panel(shade)
        if panel is not None:
            texts = widget_texts(panel)
            missing = [readable(n) for n in SHADE_KNOBS if n != "ramp" and readable(n) not in texts]
            # A parametric control has no label in the panel, only its curve editor.
            curves = [w for w in panel.findChildren(QWidget) if gt.class_name(w) == "CurveWidget" and w.isVisible()]
            if not curves:
                missing.append(readable("ramp"))
            check(not missing, "the Fluid2DShade panel shows its controls (missing: %s)" % (", ".join(missing) or "none"))
        shot("m411-fluid2dshade-panel.png")
        gt.close_all_panels()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
