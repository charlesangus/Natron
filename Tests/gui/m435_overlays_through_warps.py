"""Overlays are drawn and edited through the warps between their node and the viewed node.

A blue Constant feeds a Roto holding one square Bezier, then a Premult (so the matte shows as blue on
black), then a warp, and the viewer shows the warp's output with the Roto panel open. Cases, in order:
  roto-lens        LensDistortion, k1 = 0.3
  roto-splinewarp  a SplineWarp whose destination curve is a wider shape than its source
  roto-stmap       an STMap whose UV input is a LensDistortion in STMap output mode
  cornerpin-lens   the native CornerPin (a handle overlay) behind a LensDistortion
For each Roto case the test waits for the "Overlay mapping pending" cue to clear, then
  - requires the rendered top-right corner to sit well away from where the matrix alone would put it, so
    the warp is really exercised (the square is off-centre, towards a corner of the frame);
  - measures where the drawn top edge crosses a column of the viewer, against where the rendered matte's
    edge crosses it (the overlay hidden for the matte grab), and requires 1 px;
  - drags the square's top-right corner by a viewer offset and requires the corner of the re-rendered
    matte to have moved by that offset to within 3 px (the point stays under the cursor) and the
    Roto point to have moved.
After the SplineWarp drag, a press made at once after a state change, and one made at once on a frame no
pen map was prepared for, must each drag the point; the fresh-frame press must be held and replayed.
The roto-splinewarp-panels case opens the SplineWarp's panel as well as the Roto's. While the SplineWarp's
panel holds the curve hosts' viewer slot, a rubber band over where the Roto corner would be without the
warp must leave the Roto shape unselected; a click on a SplineWarp handle must select in the SplineWarp and
not the Roto; a click where the corner would be without the warp must select nothing; and a click on the
corner where the warp draws it, which the SplineWarp declines, must fall through to the Roto and select its
shape, handing the Roto the slot so that a rubber band over the drawn corner then selects the shape too.
With the Roto's panel reopened, so that it holds the slot, a
rubber band and a click on the corner where the warp draws it must select the shape, and a rubber band
and a click where the corner would be without the warp must not. The Roto selection is read from its
panel's curve list.
For the CornerPin case it compares the drawn handle with the corner of the rendered quad within 2 px, and
requires the handle to have left its matrix-only position towards the rendered corner. The offset
measured is recorded either way.

The overlay is told from the render by colour: the render is a blue matte on black with a grey frame, so
a pixel whose red or green exceeds its weakest channel is overlay. The pending cue is yellow text at the
viewer's bottom left. The overlays are toggled through the ViewerGL's toggleOverlays slot: with a Roto
panel open the O key is the Roto Object Select tool, not Hide Overlays.

Run in the natron-dev container (software GL needs the same setup as the other GUI scripts):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m435-overlays/out GUI_TEST_TIMEOUT=420 \\
        Tests/gui/run-gui-test.sh Tests/gui/m435_overlays_through_warps.py <AppImage or build/fast/App/Natron>'
Screenshots: m435_<case>_before.png and m435_<case>_after.png for each Roto case (the lens pair shows
the shapes following the lens distortion), m435_cornerpin_lens.png for the CornerPin case.

Canonical coordinates are mapped to viewer widget pixels through the ViewerGL's
natronCanonicalToWidget property [origin x, origin y, pixels per unit x, pixels per unit y].
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 560
SETTLE_MS = 500
RENDER_MS = 1500
CUE_CLEAR_TIMEOUT_S = 60.0
PLUGIN_CORNERPIN = "CornerPin"
K1 = 0.3
T_CORNER = 2
HALF_FRACTION = 0.22
FORMAT_SIZE = (1920.0, 1080.0)
OFFSET_FRACTION = 0.25
WARP_CURVE_SCALE = 1.1
PANELS_OFFSET_FRACTION = 0.0
PANELS_HALF_FRACTION = 0.1
PANELS_WARP_MARGIN_PX = 75.0
PANELS_WARP_SHIFT_PX = 40.0
PANELS_FAR_PX = 15.0
WARP_MIN_PX = 10.0
EDGE_WINDOW = 70
CORNER_RADIUS = 90
DRAG_PX = (-30.0, 25.0)
DRAG_STEPS = 6
SELECT_BEND_MIN_PX = 18.0
SELECT_INSIDE_PX = 20.0
EDGE_TOL_PX = 1.0
DRAG_TOL_PX = 3.0
HANDLE_TOL_PX = 2.0
HANDLE_MOVE_MIN_PX = 1.0
FRESH_FRAME_STEP = 7
FRESH_FRAME_ATTEMPTS = 3
HANDLE_SEARCH_PX = 40
HANDLE_WINDOW = 3
HANDLE_MIN_PIXELS = 15
DIFF_MIN = 40
OFF_TEXT_SIZE = (220, 40)
EDGE_MODE_BLACK = 1
OVERLAY_MIN = 40
BLUE_MIN = 128

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMainWindow, QTreeWidget

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = {}

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def activate():
        win = main_window()
        if win is not None:
            win.activateWindow()
            win.raise_()
            QApplication.processEvents()

    def mapping():
        value = held["gl"].property("natronCanonicalToWidget")
        if not value or len(value) != 4:
            return None
        m = tuple(float(v) for v in value)
        return m if m[2] != 0. and m[3] != 0. else None

    def to_widget(x, y):
        ox, oy, sx, sy = mapping()
        return (ox + sx * x, oy + sy * y)

    def to_canonical(wx, wy):
        ox, oy, sx, sy = mapping()
        return ((wx - ox) / sx, (wy - oy) / sy)

    def mouse(kind, wx, wy, button, buttons):
        QApplication.sendEvent(held["gl"], QMouseEvent(kind, QPointF(wx, wy), held["gl"].mapToGlobal(QPointF(wx, wy)), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def key(k, mods=Qt.NoModifier):
        QApplication.sendEvent(held["gl"], QKeyEvent(QEvent.KeyPress, k, mods))
        QApplication.sendEvent(held["gl"], QKeyEvent(QEvent.KeyRelease, k, mods))
        QApplication.processEvents()

    def create(plugin_id, panel=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create %s" % plugin_id, gt.plugin_problem(plugin_id))
        held.setdefault("nodes", []).append(node)
        return node

    def param(node, name):
        p = node.getParam(name)
        gt.require(p is not None, "%s has a parameter %s" % (node.getScriptName(), name))
        return p

    def connect(node, index, source):
        gt.require(node.connectInput(index, source), "%s input %d reads %s" % (node.getScriptName(), index, source.getScriptName()))

    def show(node):
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
        QApplication.processEvents()

    def destroy_case():
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.close_all_panels()
        for node in reversed(held.pop("nodes", [])):
            node.destroy()
        held.pop("shapes", None)
        held.pop("tree_panel", None)
        QApplication.processEvents()

    def widget_with_tip(class_name, needle):
        for w in gt.widgets_of(class_name):
            try:
                if w.isVisible() and needle in (w.toolTip() or ""):
                    return w
            except RuntimeError:
                continue
        return None

    def choose(combo, text):
        items = [str(i) for i in (combo.property("natronItems") or [])]
        for index, item in enumerate(items):
            if text.lower() in item.lower():
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
                QApplication.processEvents()
                return True
        return False

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def open_panel(node):
        app.selectNode(node, True)
        QMetaObject.invokeMethod(node_graph_view(), "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def curve_tree(node):
        """The node's curve list. The panel wrapper is held so the tree's wrapper outlives this call."""
        panel = panel_of(node)
        if panel is None:
            return None
        held["tree_panel"] = panel
        for tree in panel.findChildren(QTreeWidget):
            parent = tree.parentWidget()
            while parent is not None and parent is not panel:
                if gt.class_name(parent) == "RotoPanel":
                    return tree
                parent = parent.parentWidget()
        return None

    def curves_selected(node):
        tree = curve_tree(node)
        gt.require(tree is not None, "found %s's curve list" % node.getScriptName())
        return len(tree.selectedItems())

    def clear_curve_selection(node):
        tree = curve_tree(node)
        gt.require(tree is not None, "found %s's curve list" % node.getScriptName())
        tree.clearSelection()
        QApplication.processEvents()

    def rubber_band(start, end):
        activate()
        mouse(QEvent.MouseButtonPress, start[0], start[1], Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(QEvent.MouseMove, start[0] + (end[0] - start[0]) * i / DRAG_STEPS,
                  start[1] + (end[1] - start[1]) * i / DRAG_STEPS, Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, end[0], end[1], Qt.LeftButton, Qt.NoButton)

    def click_at(at):
        activate()
        mouse(QEvent.MouseButtonPress, at[0], at[1], Qt.LeftButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, at[0], at[1], Qt.LeftButton, Qt.NoButton)

    # ---- pixels ----------------------------------------------------------------------------

    def grab():
        QApplication.processEvents()
        gl = held["gl"]
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def overlay_weight(c):
        return c.red() + c.green() - 2 * min(c.red(), c.green(), c.blue())

    def overlay_pixel_count(img):
        """Overlay-coloured pixels, leaving out the bottom left corner: with the overlays hidden the viewer
        writes "Overlays off" there in red, which is not an overlay."""
        n = 0
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                if x < OFF_TEXT_SIZE[0] and y >= img.height() - OFF_TEXT_SIZE[1]:
                    continue
                if overlay_weight(img.pixelColor(x, y)) > 60:
                    n += 1
        return n

    def cue_visible(img):
        """The yellow pending text: the cue's own colour is (200, 200, 0), at the bottom left. The overlay's
        orange handles have a green well below their red, so they do not match."""
        for y in range(max(0, img.height() - 80), img.height()):
            for x in range(0, min(img.width(), 360)):
                c = img.pixelColor(x, y)
                if c.red() > 150 and c.green() > 150 and c.blue() < 70 and abs(c.red() - c.green()) < 40:
                    return True
        return False

    def toggle_overlays():
        QMetaObject.invokeMethod(held["gl"], "toggleOverlays")
        QApplication.processEvents()

    def edge_crossing(img, x, y_expected):
        """Sub-pixel y where blue rises through half along column x going down, near y_expected."""
        y0 = max(1, int(y_expected) - EDGE_WINDOW)
        y1 = min(img.height() - 1, int(y_expected) + EDGE_WINDOW)
        for y in range(y0, y1):
            b0 = img.pixelColor(x, y - 1).blue()
            b1 = img.pixelColor(x, y).blue()
            if b0 < BLUE_MIN <= b1:
                return (y - 1 + 0.5) + (BLUE_MIN - b0) / float(b1 - b0)
        return None

    def overlay_crossing(img, x, y_expected):
        """Weighted centre in y of the overlay cluster nearest y_expected along column x, or None."""
        y0 = max(0, int(y_expected) - EDGE_WINDOW)
        y1 = min(img.height(), int(y_expected) + EDGE_WINDOW)
        clusters = []
        current = []
        for y in range(y0, y1):
            w = overlay_weight(img.pixelColor(x, y))
            if w > 30:
                current.append((y + 0.5, float(w)))
            elif current:
                clusters.append(current)
                current = []
        if current:
            clusters.append(current)
        best = None
        for cl in clusters:
            total = sum(w for _, w in cl)
            centre = sum(y * w for y, w in cl) / total
            if best is None or abs(centre - y_expected) < abs(best - y_expected):
                best = centre
        return best

    def render_corner(img, w0, v):
        """The blue pixel (x, y) furthest along v within CORNER_RADIUS of w0: the rendered corner."""
        best, best_dot = None, -1e9
        cx, cy = int(round(w0[0])), int(round(w0[1]))
        for y in range(max(0, cy - CORNER_RADIUS), min(img.height(), cy + CORNER_RADIUS)):
            for x in range(max(0, cx - CORNER_RADIUS), min(img.width(), cx + CORNER_RADIUS)):
                if img.pixelColor(x, y).blue() >= BLUE_MIN:
                    d = (x + 0.5 - w0[0]) * v[0] + (y + 0.5 - w0[1]) * v[1]
                    if d > best_dot:
                        best, best_dot = (x + 0.5, y + 0.5), d
        return best

    def handle_near(drawn, plain, near):
        """Centre of the handle the overlay draws near `near`: the densest HANDLE_WINDOW-radius block of pixels
        that differ between the frame with overlays and the frame without. Lines and labels are sparser than
        the handle's filled square, so they do not pull the centre."""
        cx, cy = int(round(near[0])), int(round(near[1]))
        changed = set()
        for y in range(max(0, cy - HANDLE_SEARCH_PX), min(drawn.height(), cy + HANDLE_SEARCH_PX)):
            for x in range(max(0, cx - HANDLE_SEARCH_PX), min(drawn.width(), cx + HANDLE_SEARCH_PX)):
                a, b = drawn.pixelColor(x, y), plain.pixelColor(x, y)
                if max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue())) > DIFF_MIN:
                    changed.add((x, y))
        best, best_count = None, 0
        for (x, y) in changed:
            block = [(i, j) for i in range(x - HANDLE_WINDOW, x + HANDLE_WINDOW + 1)
                     for j in range(y - HANDLE_WINDOW, y + HANDLE_WINDOW + 1) if (i, j) in changed]
            if len(block) > best_count:
                best, best_count = block, len(block)
        if best is None or best_count < HANDLE_MIN_PIXELS:
            return None
        return (sum(i + 0.5 for i, _ in best) / len(best), sum(j + 0.5 for _, j in best) / len(best))

    def unit(dx, dy):
        n = math.hypot(dx, dy) or 1.0
        return (dx / n, dy / n)

    # ---- scene -----------------------------------------------------------------------------

    def square(offset=OFFSET_FRACTION, fraction=HALF_FRACTION):
        """(ax, ay, half) in canonical units: a square of `fraction` of the viewer, centred towards the
        top right corner of the frame so the lens bends its top right corner clearly."""
        gl = held["gl"]
        cx = FORMAT_SIZE[0] / 2.0 * (1.0 + offset)
        cy = FORMAT_SIZE[1] / 2.0 * (1.0 + offset)
        ox, oy, sx, sy = mapping()
        half = fraction * min(gl.width(), gl.height()) / min(abs(sx), abs(sy))
        return float(round(cx)), float(round(cy)), float(round(half))

    def corners(ax, ay, half):
        return [(ax - half, ay - half), (ax + half, ay - half), (ax + half, ay + half), (ax - half, ay + half)]

    def make_square(ctx, pts, t):
        bez = ctx.createBezier(pts[0][0], pts[0][1], t)
        gt.require(bez is not None, "createBezier made a curve")
        for p in pts[1:]:
            bez.addControlPoint(p[0], p[1])
        bez.setCurveFinished(True)
        held.setdefault("shapes", []).append(bez)
        return bez

    def matte_source(ax, ay, half, t):
        """Blue Constant -> Roto (the square) -> Premult. Returns (roto node, shape, premult node)."""
        bg = create("Constant")
        param(bg, "color").set(0.0, 0.0, 1.0, 0.0)
        roto = create("Roto", True)
        connect(roto, 0, bg)
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "the Roto node has a roto context")
        shape = make_square(ctx, corners(ax, ay, half), t)
        premult = create("Premult")
        connect(premult, 0, roto)
        return roto, shape, premult, bg

    def build_lens(ax, ay, half, t):
        roto, shape, premult, bg = matte_source(ax, ay, half, t)
        lens = create("LensDistortion")
        param(lens, "k1").set(K1)
        connect(lens, 0, premult)
        return roto, shape, lens

    def build_splinewarp(ax, ay, half, t, big=None, shift=None):
        """The source curve is a square of half side `big` (WARP_CURVE_SCALE * half by default). With `shift`
        the destination is the source moved by -shift on both axes, otherwise it pushes in one corner."""
        roto, shape, premult, bg = matte_source(ax, ay, half, t)
        warp = create("SplineWarp")
        connect(warp, 0, premult)
        ctx = warp.getRotoContext()
        sw = warp.getSplineWarp()
        gt.require(ctx is not None and sw is not None, "the SplineWarp has curves and links")
        if big is None:
            # The source curve hugs the matte so the warp's displacement is nearly whole at its corners.
            big = WARP_CURVE_SCALE * half
        src = make_square(ctx, corners(ax, ay, big), t)
        dst_pts = corners(ax, ay, big)
        if shift is not None:
            dst_pts = [(x - shift, y - shift) for x, y in dst_pts]
        else:
            # The destination equals the source except at the tested top right corner, which it pushes
            # inwards, so that corner's displacement is not lost to the shear of a symmetric reshape.
            sx = abs(mapping()[2])
            push = 40.0 / math.sqrt(2.0) / sx
            dst_pts[T_CORNER] = (dst_pts[T_CORNER][0] - push, dst_pts[T_CORNER][1] - push)
        dst = make_square(ctx, dst_pts, t)
        held["warp"] = sw
        held["warp_node"] = warp
        link = sw.link(src, dst)
        gt.require(link is not None, "the SplineWarp links its source and destination curves")
        return roto, shape, warp

    def build_stmap(ax, ay, half, t):
        roto, shape, premult, bg = matte_source(ax, ay, half, t)
        lens = create("LensDistortion")
        param(lens, "k1").set(K1)
        connect(lens, 0, bg)
        param(lens, "outputMode").set("STMap")
        stmap = create("STMap")
        connect(stmap, 0, lens)
        connect(stmap, 1, premult)
        return roto, shape, stmap

    # ---- the Roto cases ----------------------------------------------------------------------

    def wait_cue_clear(label):
        state = {"clean": 0}

        def clear():
            if cue_visible(grab()):
                state["clean"] = 0
                return False
            state["clean"] += 1
            return state["clean"] >= 3

        ok = yield ("until", clear, CUE_CLEAR_TIMEOUT_S)
        check(ok, "%s: the Overlay mapping pending cue clears" % label)
        ok = yield ("until", lambda: held["pyviewer"].isOverlayPenMapReady(), CUE_CLEAR_TIMEOUT_S)
        check(ok, "%s: the overlay pen map is ready" % label)
        yield ("sleep", SETTLE_MS)

    def roto_case(label, build):
        gt.section(label)
        t = app.timelineGetTime()
        ax, ay, half = square()
        roto, shape, viewed = build(ax, ay, half, t)
        show(viewed)
        yield ("sleep", RENDER_MS)
        activate()
        key(Qt.Key_Q)
        yield from wait_cue_clear(label)
        gt.shot("m435_%s_before.png" % label)

        # The top edge: drawn overlay against rendered matte, in the column of the top edge's middle.
        mid = to_widget(ax, ay + half)
        column = int(round(mid[0]))
        with_overlay = grab()
        drawn_pixels = overlay_pixel_count(with_overlay)
        check(drawn_pixels >= OVERLAY_MIN, "%s: the Roto overlay is drawn (%d overlay pixels)" % (label, drawn_pixels))
        drawn_edge = overlay_crossing(with_overlay, column, mid[1])
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        matte = grab()
        hidden_pixels = overlay_pixel_count(matte)
        check(hidden_pixels < drawn_pixels / 4, "%s: toggling the overlays off leaves %d overlay-coloured pixels" % (label, hidden_pixels))
        rendered_edge = edge_crossing(matte, column, mid[1])
        check(drawn_edge is not None and rendered_edge is not None,
              "%s: found the drawn edge (%r) and the rendered edge (%r) in column %d" % (label, drawn_edge, rendered_edge, column))
        if drawn_edge is not None and rendered_edge is not None:
            check(abs(drawn_edge - rendered_edge) <= EDGE_TOL_PX,
                  "%s: the drawn top edge is at y = %.2f and the rendered matte edge at y = %.2f (within %g px; matrix-only position y = %.2f)"
                  % (label, drawn_edge, rendered_edge, EDGE_TOL_PX, mid[1]))

        # The corner drag: press where the matte's corner is rendered, move by DRAG_PX, release.
        corner = corners(ax, ay, half)[T_CORNER]
        w0 = to_widget(*corner)
        centre = to_widget(ax, ay)
        v = unit(w0[0] - centre[0], w0[1] - centre[1])
        start = render_corner(matte, w0, v)
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        gt.require(start is not None, "%s: found the rendered corner near (%.0f, %.0f)" % (label, w0[0], w0[1]))
        bend = math.hypot(start[0] - w0[0], start[1] - w0[1])
        check(bend >= WARP_MIN_PX, "%s: the warp moves the rendered corner %.1f px off its matrix-only position (at least %g)"
              % (label, bend, WARP_MIN_PX))
        before = shape.getControlPointPosition(T_CORNER, t)
        held["quick_home"] = before
        end = (start[0] + DRAG_PX[0], start[1] + DRAG_PX[1])
        report("NOTE %s: matrix-only corner at widget (%.1f, %.1f), rendered at (%.1f, %.1f), pen to (%.1f, %.1f)"
               % (label, w0[0], w0[1], start[0], start[1], end[0], end[1]))
        activate()
        mouse(QEvent.MouseButtonPress, start[0], start[1], Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(QEvent.MouseMove, start[0] + (end[0] - start[0]) * i / DRAG_STEPS,
                  start[1] + (end[1] - start[1]) * i / DRAG_STEPS, Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, end[0], end[1], Qt.LeftButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        yield from wait_cue_clear(label)
        gt.shot("m435_%s_after.png" % label)
        after = shape.getControlPointPosition(T_CORNER, t)
        moved = math.hypot(after[0] - before[0], after[1] - before[1])
        ox, oy, sx, sy = mapping()
        matrix_delta = (DRAG_PX[0] / sx, DRAG_PX[1] / sy)
        report("NOTE %s: the Roto point moved from (%.2f, %.2f) to (%.2f, %.2f), by (%.2f, %.2f); the matrix-only drag would be (%.2f, %.2f)"
               % (label, before[0], before[1], after[0], after[1], after[0] - before[0], after[1] - before[1],
                  matrix_delta[0], matrix_delta[1]))
        check(moved > 0.5 / min(abs(sx), abs(sy)), "%s: the drag moved the Roto point (by %.2f units)" % (label, moved))

        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        matte_after = grab()
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        w1 = to_widget(*after[:2])
        stop = render_corner(matte_after, (end[0], end[1]), v)
        gt.require(stop is not None, "%s: found the rendered corner after the drag" % label)
        actual = (stop[0] - start[0], stop[1] - start[1])
        error = math.hypot(actual[0] - DRAG_PX[0], actual[1] - DRAG_PX[1])
        check(error <= DRAG_TOL_PX,
              "%s: the rendered corner moved by (%.1f, %.1f) px for a pen drag of (%.1f, %.1f), off by %.2f px (within %g; matrix-only target at (%.1f, %.1f))"
              % (label, actual[0], actual[1], DRAG_PX[0], DRAG_PX[1], error, DRAG_TOL_PX, w1[0], w1[1]))

        if label == "roto-splinewarp":
            yield from quick_press_case(label, shape, t, stop)
            yield from fresh_frame_press_case(label, shape, t, start, v)

    def quick_press_case(label, shape, t, press_at):
        """A state change, then a press-drag-release at once, without waiting for the pen map. The press must
        be held and replayed, not fall to a rectangle selection that clears the Roto selection."""
        gt.section("%s-quick-press" % label)
        viewer = held["pyviewer"]
        before = shape.getControlPointPosition(T_CORNER, t)
        sx, sy = mapping()[2], mapping()[3]
        param(held["warp_node"], "mix").set(0.99)
        # Press where the point is drawn now: the drag above left the rendered corner at press_at, and the
        # mix change moves it by at most a pixel or so.
        end = (press_at[0] - DRAG_PX[0], press_at[1] - DRAG_PX[1])
        activate()
        ready_before = viewer.isOverlayPenMapReady()
        mouse(QEvent.MouseButtonPress, press_at[0], press_at[1], Qt.LeftButton, Qt.LeftButton)
        held_after_press = viewer.hasHeldOverlayPress()
        path = viewer.getLastOverlayPressPath()
        for i in range(1, DRAG_STEPS + 1):
            mouse(QEvent.MouseMove, press_at[0] + (end[0] - press_at[0]) * i / DRAG_STEPS,
                  press_at[1] + (end[1] - press_at[1]) * i / DRAG_STEPS, Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, end[0], end[1], Qt.LeftButton, Qt.NoButton)
        report("NOTE %s: pen map ready before the press: %r; press path: %s; held right after it: %r"
               % (label, ready_before, path, held_after_press))
        # While the map for the new mix prepares, the map prepared for the same warps, frame and view
        # before the edit stands in ("earlier"), or the new one may land before the press ("current").
        # Only with neither must the press be held; it must never fall through ("none", "direct").
        if not ready_before:
            check(path in ("held", "earlier", "current"),
                  "%s: a press while the pen map was preparing is held or taken through a prepared map (path %s)"
                  % (label, path))
        check(held_after_press == (path == "held"),
              "%s: the press is held exactly when its path says so (held %r, path %s)" % (label, held_after_press, path))
        ok = yield ("until", lambda: not viewer.hasHeldOverlayPress(), CUE_CLEAR_TIMEOUT_S)
        check(ok, "%s: the held press is replayed or dropped" % label)
        yield from wait_cue_clear(label)
        after = shape.getControlPointPosition(T_CORNER, t)
        moved = math.hypot(after[0] - before[0], after[1] - before[1])
        report("NOTE %s: the quick-press drag moved the Roto point from (%.2f, %.2f) to (%.2f, %.2f), by %.2f units"
               % (label, before[0], before[1], after[0], after[1], moved))
        check(moved > 0.5 / min(abs(sx), abs(sy)), "%s: the quick-press drag moved the Roto point (the selection was kept)" % label)
        # The drag reverses the first one, so the point returns to near where it started.
        home = math.hypot((after[0] - held["quick_home"][0]) * sx, (after[1] - held["quick_home"][1]) * sy)
        check(home <= 2 * DRAG_TOL_PX,
              "%s: the quick-press drag moved the point back by the expected amount (%.2f px off its start; within %g)"
              % (label, home, 2 * DRAG_TOL_PX))

    def fresh_frame_press_case(label, shape, t, near, v):
        """A press at once on a frame no pen map was prepared for, so no earlier map can stand in: the press
        must be held, then replayed when the map is ready, dragging the point by the pen's offset. The pool may
        in principle prepare the map between the seek and the press, so up to FRESH_FRAME_ATTEMPTS fresh
        frames are tried; at least one press must be held, and every press must drag the point."""
        gt.section("%s-fresh-frame-press" % label)
        viewer = held["pyviewer"]
        sx, sy = mapping()[2], mapping()[3]
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        matte = grab()
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        press_at = render_corner(matte, near, v)
        gt.require(press_at is not None, "%s: found the rendered corner before the fresh-frame presses" % label)
        drag = DRAG_PX
        holds = 0
        for attempt in range(1, FRESH_FRAME_ATTEMPTS + 1):
            frame = t + FRESH_FRAME_STEP * attempt
            before = shape.getControlPointPosition(T_CORNER, frame)
            end = (press_at[0] + drag[0], press_at[1] + drag[1])
            activate()
            viewer.seek(frame)
            # The press is sent without processing events after it, so that the hold cannot end before
            # it is read.
            QApplication.sendEvent(held["gl"], QMouseEvent(QEvent.MouseButtonPress, QPointF(press_at[0], press_at[1]), held["gl"].mapToGlobal(QPointF(press_at[0], press_at[1])),
                                                           Qt.LeftButton, Qt.LeftButton, Qt.NoModifier))
            held_after_press = viewer.hasHeldOverlayPress()
            path = viewer.getLastOverlayPressPath()
            QApplication.processEvents()
            for i in range(1, DRAG_STEPS + 1):
                mouse(QEvent.MouseMove, press_at[0] + drag[0] * i / DRAG_STEPS,
                      press_at[1] + drag[1] * i / DRAG_STEPS, Qt.NoButton, Qt.LeftButton)
            mouse(QEvent.MouseButtonRelease, end[0], end[1], Qt.LeftButton, Qt.NoButton)
            report("NOTE %s: attempt %d at frame %d: press path %s, held right after it: %r"
                   % (label, attempt, frame, path, held_after_press))
            check(path in ("held", "current", "earlier"),
                  "%s: a press on fresh frame %d is held or taken through a prepared map (path %s)"
                  % (label, frame, path))
            check(held_after_press == (path == "held"),
                  "%s: the press on frame %d is held exactly when its path says so (held %r, path %s)"
                  % (label, frame, held_after_press, path))
            if path == "held":
                holds += 1
            ok = yield ("until", lambda: not viewer.hasHeldOverlayPress(), CUE_CLEAR_TIMEOUT_S)
            check(ok, "%s: the press on frame %d is replayed or dropped" % (label, frame))
            check(viewer.getLastOverlayPressPath() == path,
                  "%s: the press path on frame %d stays %s after the replay" % (label, frame, path))
            yield from wait_cue_clear("%s frame %d" % (label, frame))
            after = shape.getControlPointPosition(T_CORNER, frame)
            moved = math.hypot(after[0] - before[0], after[1] - before[1])
            report("NOTE %s: the drag on frame %d moved the Roto point from (%.2f, %.2f) to (%.2f, %.2f), by %.2f units"
                   % (label, frame, before[0], before[1], after[0], after[1], moved))
            check(moved > 0.5 / min(abs(sx), abs(sy)),
                  "%s: the drag on frame %d moved the Roto point (the selection was kept)" % (label, frame))
            toggle_overlays()
            yield ("sleep", SETTLE_MS)
            matte_after = grab()
            toggle_overlays()
            yield ("sleep", SETTLE_MS)
            stop = render_corner(matte_after, end, v)
            gt.require(stop is not None, "%s: found the rendered corner after the drag on frame %d" % (label, frame))
            actual = (stop[0] - press_at[0], stop[1] - press_at[1])
            error = math.hypot(actual[0] - drag[0], actual[1] - drag[1])
            check(error <= DRAG_TOL_PX,
                  "%s: on frame %d the rendered corner moved by (%.1f, %.1f) px for a pen drag of (%.1f, %.1f), off by %.2f px (within %g)"
                  % (label, frame, actual[0], actual[1], drag[0], drag[1], error, DRAG_TOL_PX))
            if holds:
                break
            # The next frame holds the point where this drag left it; the next drag goes back.
            press_at = stop
            drag = (-drag[0], -drag[1])
        check(holds > 0, "%s: at least one of %d presses on a fresh frame was held" % (label, FRESH_FRAME_ATTEMPTS))
        viewer.seek(t)
        yield ("sleep", RENDER_MS)

    # ---- both panels open -------------------------------------------------------------------

    def click_noted(label, what, at):
        click_at(at)
        report("NOTE %s: %s at (%.1f, %.1f): press path %s"
               % (label, what, at[0], at[1], held["pyviewer"].getLastOverlayPressPath()))

    def measure_panels_corner(label, ax, ay, half, big, when, pts):
        """Fills `pts` with where the Roto corner is without the warp (w0), where the warp draws it
        (drawn), and the rubber band ends around them, all in widget pixels as the viewer is laid out now."""
        corner = corners(ax, ay, half)[T_CORNER]
        w0 = to_widget(*corner)
        centre = to_widget(ax, ay)
        v = unit(w0[0] - centre[0], w0[1] - centre[1])
        gt.shot("m435_%s%s_before.png" % (label, when))
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        matte = grab()
        matte_path = os.path.join(gt.OUT, "m435_%s%s_matte.png" % (label, when))
        if matte.save(matte_path):
            report("SHOT " + matte_path)
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        report("NOTE %s%s: viewer %dx%d, canonical to widget %r, square centre (%.0f, %.0f) half %.0f, warp curve half %.1f"
               % (label, when, held["gl"].width(), held["gl"].height(), mapping(), ax, ay, half, big))
        drawn = render_corner(matte, w0, v)
        gt.require(drawn is not None, "%s%s: found the rendered corner near (%.0f, %.0f)" % (label, when, w0[0], w0[1]))
        dx, dy = w0[0] - drawn[0], w0[1] - drawn[1]
        report("NOTE %s%s: the corner is at widget (%.1f, %.1f) without the warp and drawn at (%.1f, %.1f)"
               % (label, when, w0[0], w0[1], drawn[0], drawn[1]))
        gt.require(min(abs(dx), abs(dy)) >= SELECT_BEND_MIN_PX,
                   "%s%s: the warp moves the corner at least %g px on each axis (%.1f, %.1f)"
                   % (label, when, SELECT_BEND_MIN_PX, dx, dy))
        sgn = (1.0 if dx > 0 else -1.0, 1.0 if dy > 0 else -1.0)
        # Each band starts away from every drawn curve, so it is a rubber band and not a pick. The band
        # over w0 runs outwards from midway and leaves the drawn corner out; the one over the drawn corner
        # runs inwards from midway and leaves w0 out.
        far = (w0[0] + sgn[0] * PANELS_FAR_PX, w0[1] + sgn[1] * PANELS_FAR_PX)
        gl = held["gl"]
        gt.require(0 <= far[0] < gl.width() and 0 <= far[1] < gl.height(),
                   "%s%s: the rubber band start (%.0f, %.0f) is in the viewer" % (label, when, far[0], far[1]))
        pts.update(w0=w0, drawn=drawn, far=far, midway=(w0[0] - dx / 2.0, w0[1] - dy / 2.0),
                   inside=(drawn[0] - sgn[0] * SELECT_INSIDE_PX, drawn[1] - sgn[1] * SELECT_INSIDE_PX))

    def both_panels_case():
        label = "roto-splinewarp-panels"
        gt.section(label)
        t = app.timelineGetTime()
        # A pushed-in corner carries its destination handle to where it draws the Roto corner, so that handle
        # would own every press there. Moving the whole destination curve instead moves the Roto square as a
        # piece while every SplineWarp curve stays tens of pixels from the corner, drawn or not, and from
        # the band corners.
        ax, ay, half = square(PANELS_OFFSET_FRACTION, PANELS_HALF_FRACTION)
        sx = abs(mapping()[2])
        big = half + PANELS_WARP_MARGIN_PX / sx
        roto, shape, warp = build_splinewarp(ax, ay, half, t, big, PANELS_WARP_SHIFT_PX / sx)
        # The curves reach the format's edges, which Boundary Bbox holds still; the thin-plate solve then
        # folds the square instead of moving it. Without it a translated curve pair is an exact translation.
        param(warp, "boundaryBbox").set(False)
        show(warp)
        yield ("sleep", RENDER_MS)
        # A new Roto starts on its Bezier drawing tool, under which a press makes a point wherever it
        # lands, so no press falls through to it. Its selection tool is chosen while it holds the slot.
        activate()
        key(Qt.Key_Q)
        open_panel(warp)
        ok = yield ("until", lambda: panel_of(warp) is not None and panel_of(roto) is not None, POLL_TIMEOUT_S)
        gt.require(ok, "%s: the Roto and SplineWarp panels are both open" % label)
        ok = yield from gt.wait_viewer_interface(warp, POLL_TIMEOUT_S)
        gt.require(ok, "%s: the SplineWarp viewer interface is up" % label)
        yield ("sleep", RENDER_MS)
        yield from wait_cue_clear(label)

        pts = {}
        yield from measure_panels_corner(label, ax, ay, half, big, "", pts)
        w0, drawn, midway, inside, far = pts["w0"], pts["drawn"], pts["midway"], pts["inside"], pts["far"]

        # The SplineWarp's panel opened last, so it holds the slot; the Roto overlay takes no pen events.
        clear_curve_selection(roto)
        rubber_band(far, midway)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 0,
              "%s: with the SplineWarp panel active, a rubber band over the unwarped corner leaves the Roto shape unselected (%d selected)"
              % (label, curves_selected(roto)))

        # Presses the SplineWarp declines fall through to the Roto overlay drawn behind its slot. A
        # SplineWarp corner away from the tested one, where the warp leaves the Roto overlay apart.
        warp_corner = to_widget(*corners(ax, ay, big)[0])
        clear_curve_selection(warp)
        clear_curve_selection(roto)
        click_noted(label, "click on a SplineWarp handle", warp_corner)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(warp) >= 1,
              "%s: a click on a SplineWarp handle selects in the SplineWarp (%d selected)" % (label, curves_selected(warp)))
        check(curves_selected(roto) == 0,
              "%s: a click on a SplineWarp handle leaves the Roto shape unselected (%d selected)" % (label, curves_selected(roto)))

        click_noted(label, "click on the unwarped corner, SplineWarp panel active", w0)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 0,
              "%s: with the SplineWarp panel active, a click on the unwarped corner selects nothing (%d selected)"
              % (label, curves_selected(roto)))

        click_noted(label, "click on the drawn corner, SplineWarp panel active", drawn)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 1,
              "%s: with the SplineWarp panel active, a click on the drawn corner selects the Roto shape (%d selected)"
              % (label, curves_selected(roto)))

        # The press that fell through handed the Roto its slot, so the rubber band, which only the slot's
        # holder takes, now reaches it. The slot's holder brings its own viewer toolbar, whose height
        # resizes the viewer and moves every widget position measured above.
        yield from wait_cue_clear(label)
        yield from measure_panels_corner(label, ax, ay, half, big, "-fell-through", pts)
        w0, drawn, midway, inside, far = pts["w0"], pts["drawn"], pts["midway"], pts["inside"], pts["far"]
        clear_curve_selection(roto)
        rubber_band(midway, inside)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 1,
              "%s: after the click fell through to it, a rubber band over the drawn corner selects the Roto shape (%d selected)"
              % (label, curves_selected(roto)))
        clear_curve_selection(roto)

        # Reopening the Roto panel hands it the slot, with the SplineWarp panel still open.
        QMetaObject.invokeMethod(panel_of(roto), "closePanel")
        QApplication.processEvents()
        ok = yield ("until", lambda: panel_of(roto) is None, POLL_TIMEOUT_S)
        gt.require(ok, "%s: closed the Roto panel" % label)
        open_panel(roto)
        ok = yield ("until", lambda: panel_of(roto) is not None and panel_of(warp) is not None, POLL_TIMEOUT_S)
        gt.require(ok, "%s: reopened the Roto panel with the SplineWarp panel open" % label)
        ok = yield from gt.wait_viewer_interface(roto, POLL_TIMEOUT_S)
        gt.require(ok, "%s: the Roto viewer interface is up" % label)
        yield ("sleep", SETTLE_MS)
        activate()
        key(Qt.Key_Q)
        yield from wait_cue_clear(label)
        gt.shot("m435_%s.png" % label)
        yield from measure_panels_corner(label, ax, ay, half, big, "-reopened", pts)
        w0, drawn, midway, inside, far = pts["w0"], pts["drawn"], pts["midway"], pts["inside"], pts["far"]

        rubber_band(far, midway)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 0,
              "%s: a rubber band over the unwarped corner leaves the Roto shape unselected (%d selected)"
              % (label, curves_selected(roto)))

        rubber_band(midway, inside)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 1,
              "%s: a rubber band over the drawn corner selects the Roto shape (%d selected)" % (label, curves_selected(roto)))

        click_noted(label, "click on the unwarped corner, Roto panel active", w0)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 0,
              "%s: a click on the unwarped corner selects nothing (%d selected)" % (label, curves_selected(roto)))

        click_noted(label, "click on the drawn corner, Roto panel active", drawn)
        yield ("sleep", SETTLE_MS)
        check(curves_selected(roto) == 1,
              "%s: a click on the drawn corner selects the Roto shape (%d selected)" % (label, curves_selected(roto)))

    # ---- the CornerPin case -------------------------------------------------------------------

    def cornerpin_case():
        label = "cornerpin-lens"
        gt.section(label)
        ax, ay, half = square()
        bg = create("Constant")
        param(bg, "color").set(0.0, 0.0, 1.0, 1.0)
        cp = create(PLUGIN_CORNERPIN, True)
        connect(cp, 0, bg)
        # Under the default Input edge mode a Constant extends over the whole frame, so no quad corner is visible.
        param(cp, "edgeMode").setValue(EDGE_MODE_BLACK)
        pts = corners(ax, ay, half)
        yield ("sleep", RENDER_MS)
        # CornerPin's to1..to4 run bottom left, bottom right, top right, top left. They are set after the
        # connection, which makes them follow the source.
        for i, p in enumerate(pts):
            param(cp, "to%d" % (i + 1)).set(p[0], p[1])
        lens = create("LensDistortion")
        param(lens, "k1").set(K1)
        connect(lens, 0, cp)
        show(lens)
        yield ("sleep", RENDER_MS)
        activate()
        yield from wait_cue_clear(label)
        gt.shot("m435_cornerpin_lens.png")

        w0 = to_widget(*pts[T_CORNER])
        centre = to_widget(ax, ay)
        v = unit(w0[0] - centre[0], w0[1] - centre[1])
        with_overlay = grab()
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        matte = grab()
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        rendered = render_corner(matte, w0, v)
        check(rendered is not None, "%s: the quad's corner is rendered near (%.0f, %.0f)" % (label, w0[0], w0[1]))
        if rendered is None:
            return
        handle = handle_near(with_overlay, matte, rendered)
        check(handle is not None, "%s: a CornerPin handle is drawn near the rendered corner (%.0f, %.0f)" % (label, rendered[0], rendered[1]))
        if handle is None:
            return
        offset = math.hypot(handle[0] - rendered[0], handle[1] - rendered[1])
        shift = (rendered[0] - w0[0], rendered[1] - w0[1])
        moved = (handle[0] - w0[0], handle[1] - w0[1])
        report("NOTE %s: matrix-only position (%.1f, %.1f), rendered corner (%.1f, %.1f), drawn handle (%.1f, %.1f); handle off the rendered corner by %.2f px"
               % (label, w0[0], w0[1], rendered[0], rendered[1], handle[0], handle[1], offset))
        check(offset <= HANDLE_TOL_PX,
              "%s: the handle is within %g px of where the render moves its point (%.2f px)" % (label, HANDLE_TOL_PX, offset))
        along = (moved[0] * shift[0] + moved[1] * shift[1]) / (math.hypot(*shift) or 1.0)
        check(math.hypot(*shift) < HANDLE_MOVE_MIN_PX or along >= HANDLE_MOVE_MIN_PX * 0.5,
              "%s: the handle left its matrix-only position towards the rendered corner (moved %.2f px along a %.2f px shift)"
              % (label, along, math.hypot(*shift)))

    # ---- driver ------------------------------------------------------------------------------

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        gt.close_all_panels()
        gt.section("setup")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        held["viewer"] = viewer
        held["pyviewer"] = app.getViewer(viewer.getScriptName())
        gt.require(held["pyviewer"] is not None, "the Viewer has a Python handle")
        probe = create("Constant")
        show(probe)
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        held["gl"] = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()][0]
        view_combo = widget_with_tip("ComboBox", "View:")
        gt.require(view_combo is not None, "found the viewer's View menu")
        check(choose(view_combo, "Un-tone-mapped") or choose(view_combo, "Raw"),
              "the viewer shows the Un-tone-mapped (or Raw) view")
        activate()
        ok = yield ("until", lambda: mapping() is not None, POLL_TIMEOUT_S)
        gt.require(ok, "the viewer publishes natronCanonicalToWidget")
        yield ("sleep", RENDER_MS)
        destroy_case()
        yield ("sleep", SETTLE_MS)

        for label, build in (("roto-lens", build_lens), ("roto-splinewarp", build_splinewarp), ("roto-stmap", build_stmap)):
            yield from roto_case(label, build)
            destroy_case()
            yield ("sleep", SETTLE_MS)
        yield from both_panels_case()
        destroy_case()
        yield ("sleep", SETTLE_MS)
        yield from cornerpin_case()
        destroy_case()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
