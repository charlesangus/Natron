"""Fluid2D in the GUI: a small Radial near the bottom of a 2K frame feeds a Closed Fluid2D shown in the viewer.

Graph: Radial -> Fluid2D (Closed, every other knob at its default) -> Viewer1. The Radial is a soft
disc of alpha 1 at the bottom of the format, so Fluid2D's default Density and Temperature
Channels (Alpha) inject smoke and heat there and Buoyancy lifts it. The viewer shows Fluid2D's RGBA
density preview.

Checks:
  - graph: Fluid2D is a Fluid2D node whose Source is the Radial, Closed boundary, on a 2K format;
  - playback: the timeline steps through frames 1 to LAST_FRAME, each shown in the viewer; frames
    EARLY_FRAME and LAST_FRAME are screenshot;
  - density: at frame 48 the viewer shows density (lit pixels), and its centroid and its topmost lit
    row are above those at frame 12;
  - proxy: with the viewer at proxy 1/2 the frame-48 picture matches the full-resolution one at the
    same screen size within PROXY_TOLERANCE (mean luma difference of PROXY_BLOCK-pixel blocks, 0..255)
    and lights about as many pixels;
  - cancel: after Reset, playback is started and paused mid-play; a timer on the main thread fires
    within RESPONSIVE_MS during and after it, and frame 48 afterwards looks like it did before.
Not covered: the pixels' float values (the viewer is read from a screen grab, 8 bit).
Screenshots: m410-fluid2d-frame12.png, m410-fluid2d-frame48-full.png and
m410-fluid2d-frame48-proxy.png in $NATRON_GUI_TEST_OUT.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m410_fluid2d.py
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_TIMEOUT_S = 90.0
WATCHDOG_S = 900
SETTLE_POLL_MS = 500
PLAY_MS = 800
RESPONSIVE_MS = 500
EARLY_FRAME = 12
LAST_FRAME = 48
FORMAT_NAME = "2K_DCP"
FORMAT_WIDTH = 2048
SOURCE_SIZE = 160
SOURCE_BOTTOM = 40
SOURCE_SOFTNESS = 40.0
PROXY_LEVEL = 1
# Luma on the 0..255 screen scale from which a pixel counts as showing smoke, and the step the
# screen grab is read at.
LIT_LEVEL = 24
SAMPLE_STEP = 4
PROXY_BLOCK = 16
PROXY_TOLERANCE = 8.0
PROXY_LIT_RATIO = 0.25
# How many format pixels higher the smoke's centroid and topmost lit row at frame 48 must be than
# at frame 12.
CENTROID_RISE_MIN_PX = 10
TOP_RISE_MIN_PX = 40
FORMAT_HEIGHT = 1080
# Luma from which a pixel counts as part of the format border when the displayed rect is located,
# the fraction of the longest bright line a row or column needs to be a border line, and the
# number of screen pixels kept clear of the border when sampling inside it.
BORDER_LEVEL = 100
BORDER_LINE_FRACTION = 0.8
BORDER_INSET = 3
BORDER_ASPECT_TOLERANCE = 0.03
# Two grabs of the same frame at different times must agree this closely (mean luma difference).
REPEAT_TOLERANCE = 3.0

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import QRect, QTimer
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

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

    def viewer_widget():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        return hold(found[0]) if found else None

    def grab():
        """The viewer's pixels as seen on screen; a widget grab of the GL viewer can come out blank."""
        QApplication.processEvents()
        w = viewer_widget()
        if w is None:
            return None
        origin = w.mapToGlobal(w.rect().topLeft())
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        return screen.copy(QRect(origin.x(), origin.y(), w.width(), w.height())).toImage()

    def luma_grid(img, step):
        """Rows of luma (0..255) read every step pixels."""
        rows = []
        for y in range(0, img.height(), step):
            row = []
            for x in range(0, img.width(), step):
                c = img.pixelColor(x, y)
                row.append((c.red() + c.green() + c.blue()) / 3.0)
            rows.append(row)
        return rows

    def stats(grid):
        """(lit sample count, centroid row, topmost lit row) of the samples above LIT_LEVEL, rows in
        screen samples with y down; the centroid and top are None when nothing is lit."""
        lit = 0
        weight = 0.0
        moment = 0.0
        top = None
        for j, row in enumerate(grid):
            for v in row:
                if v > LIT_LEVEL:
                    lit += 1
                    weight += v
                    moment += v * j
                    if top is None:
                        top = j
        if lit == 0:
            return 0, None, None
        return lit, moment / weight, top

    def luma_at(img, x, y):
        c = img.pixelColor(x, y)
        return (c.red() + c.green() + c.blue()) / 3.0

    def format_rect(img):
        """(left, top, right, bottom) screen pixels of the format border drawn in the viewer, or None.
        The border is the only long bright line in the grab; the smoke is far shorter."""
        cols = [0] * img.width()
        rows = [0] * img.height()
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                if luma_at(img, x, y) > BORDER_LEVEL:
                    cols[x] += 1
                    rows[y] += 1
        if max(cols) == 0 or max(rows) == 0:
            return None
        xs = [x for x, n in enumerate(cols) if n >= BORDER_LINE_FRACTION * max(cols)]
        ys = [y for y, n in enumerate(rows) if n >= BORDER_LINE_FRACTION * max(rows)]
        return min(xs), min(ys), max(xs), max(ys)

    def smoke_rows(img, rect):
        """(lit pixel count, luma-weighted centroid row, topmost lit row) of the pixels inside rect
        (clear of the border) in format pixels from the format's top edge; None entries when nothing
        is lit."""
        left, top, right, bottom = rect
        scale = (right - left) / float(FORMAT_WIDTH)
        lit = 0
        weight = 0.0
        moment = 0.0
        first = None
        for y in range(top + BORDER_INSET, bottom - BORDER_INSET + 1):
            for x in range(left + BORDER_INSET, right - BORDER_INSET + 1):
                v = luma_at(img, x, y)
                if v > LIT_LEVEL:
                    lit += 1
                    weight += v
                    moment += v * y
                    if first is None:
                        first = y
        if lit == 0:
            return 0, None, None
        return lit, (moment / weight - top) / scale, (first - top) / scale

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

    def block_average(grid, block):
        """grid averaged over block x block samples (the last partial block is dropped)."""
        out = []
        for j in range(0, len(grid) - block + 1, block):
            row = []
            for i in range(0, len(grid[0]) - block + 1, block):
                total = 0.0
                for dj in range(block):
                    total += sum(grid[j + dj][i:i + block])
                row.append(total / (block * block))
            out.append(row)
        return out

    settled_image = [None]

    def settled_grid(want_lit):
        """Steps that wait until two grabs half a second apart agree (the viewer has stopped changing)
        and, with want_lit, show smoke; returns the sample grid, or None on a timeout."""
        deadline = time.time() + SETTLE_TIMEOUT_S
        previous = None
        while time.time() < deadline:
            yield ("sleep", SETTLE_POLL_MS)
            img = grab()
            if img is None:
                continue
            grid = luma_grid(img, SAMPLE_STEP)
            if previous is not None and mean_difference(previous, grid) == 0.0 and (not want_lit or stats(grid)[0] > 0):
                settled_image[0] = img
                return grid
            previous = grid
        return None

    def show_frame(py_viewer, frame, want_lit):
        py_viewer.seek(frame)
        ok = yield ("until", lambda: app.timelineGetTime() == frame, POLL_TIMEOUT_S)
        check(ok, "the timeline is at frame %d" % frame)
        grid = yield from settled_grid(want_lit)
        return grid

    def responsive(label):
        """The main thread services a timer within RESPONSIVE_MS."""
        fired = []
        started = time.time()
        QTimer.singleShot(10, lambda: fired.append(time.time()))
        ok = yield ("until", lambda: bool(fired), RESPONSIVE_MS / 1000.0)
        check(ok, "%s: a timer fires within %d ms (%.0f ms)"
              % (label, RESPONSIVE_MS, ((fired[0] if fired else time.time()) - started) * 1000.0))

    NatronEngine.natron.getSettings().getParam("autoProxyScrubbing").setValue(False)
    app.getProjectParam("frameRange").set(1, LAST_FRAME)

    # The source: a soft disc of alpha 1 near the bottom of the format, centred across it.
    radial = make("Radial", 0, 0)
    extent = param(radial, "extent")
    size_index = find_option(extent, "size")
    require(size_index >= 0, "the Radial's extent menu has a Size entry")
    extent.setValue(size_index)
    param(radial, "bottomLeft").set((FORMAT_WIDTH - SOURCE_SIZE) / 2.0, float(SOURCE_BOTTOM))
    param(radial, "size").set(float(SOURCE_SIZE), float(SOURCE_SIZE))
    param(radial, "softness").setValue(SOURCE_SOFTNESS)

    fluid = make("Fluid2D", 0, 150)
    require(fluid.connectInput(0, radial), "connect the Radial into the Fluid2D's Source")
    format_choice = param(fluid, "NatronParamFormatChoice")
    format_index = find_option(format_choice, FORMAT_NAME)
    require(format_index >= 0, "the Fluid2D's Format menu has %s" % FORMAT_NAME)
    format_choice.setValue(format_index)
    boundary = param(fluid, "boundary")
    closed_index = find_option(boundary, "closed")
    require(closed_index >= 0, "the Fluid2D's Boundary menu has Closed")
    boundary.setValue(closed_index)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 300)
    py_viewer = app.getViewer(viewer.getScriptName())
    require(py_viewer is not None, "the viewer has a Python handle")

    def steps():
        section("graph")
        check(fluid.getPluginID() == "Fluid2D", "the node is a Fluid2D (%s)" % fluid.getPluginID())
        src = fluid.getInput(0)
        check(src is not None and src.getScriptName() == radial.getScriptName(), "the Radial is the Fluid2D's Source")
        check(boundary.get() == closed_index, "the boundary is Closed")

        section("playback")
        require(viewer.connectInput(0, fluid), "connect the Viewer to the Fluid2D")
        ok = yield ("until", lambda: viewer_widget() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        started = time.monotonic()
        grids = {}
        images = {}
        for frame in range(1, LAST_FRAME + 1):
            grid = yield from show_frame(py_viewer, frame, frame >= EARLY_FRAME)
            check(grid is not None, "the viewer settles on frame %d" % frame)
            if grid is None:
                break
            if frame in (EARLY_FRAME, LAST_FRAME):
                grids[frame] = grid
                images[frame] = settled_image[0]
            if frame == EARLY_FRAME:
                shot("m410-fluid2d-frame12.png")
        report("NOTE frames 1 to %d shown in %.2f s" % (LAST_FRAME, time.monotonic() - started))
        require(LAST_FRAME in grids and EARLY_FRAME in grids, "frames %d and %d were captured" % (EARLY_FRAME, LAST_FRAME))
        shot("m410-fluid2d-frame48-full.png")

        section("density")
        rect = format_rect(images[EARLY_FRAME])
        require(rect is not None, "the format border is visible in the viewer")
        width = rect[2] - rect[0]
        height = rect[3] - rect[1]
        report("NOTE format border on screen: %s" % (rect,))
        check(abs(width / float(height) - FORMAT_WIDTH / float(FORMAT_HEIGHT)) <= BORDER_ASPECT_TOLERANCE * FORMAT_WIDTH / FORMAT_HEIGHT,
              "the located border has the format's aspect (%dx%d screen px)" % (width, height))
        lit_early, centroid_early, top_early = smoke_rows(images[EARLY_FRAME], rect)
        lit_last, centroid_last, top_last = smoke_rows(images[LAST_FRAME], rect)
        report("NOTE frame %d: %d lit pixels, centroid row %s, top row %s (format px from the top)"
               % (EARLY_FRAME, lit_early, centroid_early, top_early))
        report("NOTE frame %d: %d lit pixels, centroid row %s, top row %s (format px from the top)"
               % (LAST_FRAME, lit_last, centroid_last, top_last))
        check(lit_early > 0, "frame %d shows density (%d lit pixels)" % (EARLY_FRAME, lit_early))
        check(lit_last > 0, "frame %d shows density (%d lit pixels)" % (LAST_FRAME, lit_last))
        if lit_early > 0 and lit_last > 0:
            centroid_rise = centroid_early - centroid_last
            top_rise = top_early - top_last
            check(centroid_rise >= CENTROID_RISE_MIN_PX,
                  "the density's centroid is at least %d px higher at frame %d than at frame %d (%.0f px)"
                  % (CENTROID_RISE_MIN_PX, LAST_FRAME, EARLY_FRAME, centroid_rise))
            check(top_rise >= TOP_RISE_MIN_PX,
                  "the topmost lit row is at least %d px higher at frame %d than at frame %d (%.0f px)"
                  % (TOP_RISE_MIN_PX, LAST_FRAME, EARLY_FRAME, top_rise))

        section("proxy")
        downscale = param(viewer, "downscaleLevel")
        downscale.set(PROXY_LEVEL)
        check(downscale.get() == PROXY_LEVEL, "the viewer is at proxy level %d" % PROXY_LEVEL)
        proxy_grid = yield from settled_grid(True)
        check(proxy_grid is not None, "the viewer settles at proxy 1/2 on frame %d" % LAST_FRAME)
        shot("m410-fluid2d-frame48-proxy.png")
        if proxy_grid is not None:
            full = block_average(grids[LAST_FRAME], PROXY_BLOCK // SAMPLE_STEP)
            proxy = block_average(proxy_grid, PROXY_BLOCK // SAMPLE_STEP)
            diff = mean_difference(full, proxy)
            check(diff is not None and diff <= PROXY_TOLERANCE,
                  "the proxy picture matches the full one (mean block difference %s, limit %.1f)" % (diff, PROXY_TOLERANCE))
            lit_proxy = stats(proxy_grid)[0]
            check(abs(lit_proxy - lit_last) <= PROXY_LIT_RATIO * lit_last,
                  "the proxy lights about as many samples as the full picture (%d vs %d)" % (lit_proxy, lit_last))
        downscale.set(0)
        check(downscale.get() == 0, "the viewer is back at full resolution")
        full_again = yield from settled_grid(True)
        check(full_again is not None, "the viewer settles at full resolution again")
        if full_again is not None:
            diff = mean_difference(grids[LAST_FRAME], full_again)
            check(diff is not None and diff <= REPEAT_TOLERANCE,
                  "full resolution looks as it did before the toggle (mean difference %s)" % diff)

        section("cancel")
        param(fluid, "reset").trigger()
        py_viewer.seek(1)
        yield ("until", lambda: app.timelineGetTime() == 1, POLL_TIMEOUT_S)
        py_viewer.startForward()
        yield ("sleep", PLAY_MS)
        yield from responsive("during playback after Reset")
        py_viewer.pause()
        stopped_at = py_viewer.getCurrentFrame()
        report("NOTE playback paused at frame %d" % stopped_at)
        check(stopped_at < LAST_FRAME, "playback was cancelled before the last frame (frame %d)" % stopped_at)
        yield from responsive("after cancelling playback")
        yield ("sleep", PLAY_MS)
        yield from responsive("a moment after cancelling playback")

        grid = yield from show_frame(py_viewer, LAST_FRAME, True)
        check(grid is not None, "the viewer settles on frame %d after the cancel" % LAST_FRAME)
        if grid is not None:
            diff = mean_difference(grids[LAST_FRAME], grid)
            check(diff is not None and diff <= REPEAT_TOLERANCE,
                  "frame %d looks as it did before Reset and the cancel (mean difference %s)" % (LAST_FRAME, diff))
        yield from responsive("after the cancelled run is simulated again")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
