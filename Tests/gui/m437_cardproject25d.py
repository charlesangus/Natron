"""CardProject25D in the viewer: an upstream Roto's overlay flows through it, Frame Hold changes the output,
and its card gizmo drags, each drag one undo step.

Graph: CheckerBoard (blue checks with alpha 0, no lines) -> Roto (one square Bezier) -> Premult -> CardProject25D Source,
USDCamera -> CardProject25D Render. The camera pans: Rotate Y is keyed 0 at frame 1 and PAN_DEG at frame
PAN_FRAME. The card is placed in front of the camera at frame 1 with Frame Hold on, so at frame 1 the output
is the Source and at PAN_FRAME the patch slides across the frame. CardProject25D has no grid generator to
read, so the CheckerBoard stands in for one.

The roto-hold case keeps Hold Source on, as the node defaults: a held Source is a frame hold, and an
upstream overlay is drawn through a hold on every viewer frame as it is at the held frame. At PAN_FRAME,
away from the projection frame, the Roto overlay is the Roto at frame 1 mapped through that frame's
homography, so it sits on the rendered matte.

Cases, each on a fresh graph:
  roto-hold  The Roto panel is open, at PAN_FRAME, Hold Source on.
             - The drawn right edge of the square sits on the rendered matte's right edge within EDGE_TOL_PX,
               along the row through the square's middle, and the render moved that edge at least WARP_MIN_PX
               from where the Source has it, so the mapping is really exercised.
             - Frame Hold off changes the output, and puts the edge back where the Source has it.
             - With Frame Hold back on, a Select All tool drag of the square's bottom right control point,
               found where the drawn right and bottom edges meet, keys the shape at the projection frame
               (frame 1) and not at PAN_FRAME, moves that point at frame 1 the way it was dragged, and moves
               the drawn edge with it; one undo takes it back.
             - Clicks on the viewer toolbar's Remove Keyframe and Add Keyframe buttons take the key at frame 1
               off and put it back, and key nothing at PAN_FRAME; one undo takes back the Add Keyframe click
               and a second the Remove Keyframe click.
  gizmo      The CardProject25D panel is open, at frame 1, where the card fills the frame.
             - The gizmo is drawn once its camera arrives from the worker.
             - Two drags of the X axis handle raise Translate X; one undo takes back the second drag only and a
               second undo the first.
             - A Ctrl-drag of the X axis handle turns Rotate X by the angle swept around the card centre; one
               undo takes it back.
             - A drag of the top right corner handle sets Uniform Scale to the ratio of distances from the
               centre; one undo takes it back.

Undo goes through the panel's own Undo button slot (onUndoClicked), the stack the gizmo's edits are pushed to.
The overlays are toggled through the ViewerGL's toggleOverlays slot: with a Roto panel open the O key is a
Roto tool, not Hide Overlays.

Run in the natron-dev container (software GL needs the same setup as the other GUI scripts):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m437-card/out GUI_TEST_TIMEOUT=420 \\
        Tests/gui/run-gui-test.sh Tests/gui/m437_cardproject25d.py <AppImage or build/fast/App/Natron>'
Screenshots: m437_roto_hold.png, m437_hold_off.png, m437_roto_hold_edit.png, m437_gizmo.png,
m437_gizmo_translate.png, m437_gizmo_rotate.png, m437_gizmo_scale.png.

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
WATCHDOG_S = 400
SETTLE_MS = 500
RENDER_MS = 1500
CUE_CLEAR_TIMEOUT_S = 60.0
FORMAT_SIZE = (1920.0, 1080.0)
LAST_FRAME = 20
PAN_FRAME = 10
PAN_DEG = 3.0
# A square right of centre: a 3 degree pan moves it about 140 units, less than its half width.
SQUARE = (1100.0, 560.0, 250.0)
# Alpha 0: the Roto merges its shape over the input's alpha, so an opaque checker would leave alpha 1
# everywhere and the Premult would cut no matte, leaving no square edge to measure.
DARK_BLUE = (0.0, 0.0, 0.6, 0.0)
LIGHT_BLUE = (0.0, 0.0, 0.9, 0.0)
BLUE_MIN = 110
OVERLAY_MIN = 40
OFF_TEXT_SIZE = (220, 40)
EDGE_WINDOW = 200
EDGE_TOL_PX = 1.0
WARP_MIN_PX = 10.0
DIFF_MIN = 40
HOLD_CHANGED_MIN = 500
# The card filling the frame, as Place In Front Of Camera leaves it for an unmoved default camera.
CARD_CENTRE = (FORMAT_SIZE[0] / 2.0, FORMAT_SIZE[1] / 2.0)
CARD_CORNER = FORMAT_SIZE
# The axes are half the card's height long, which spans half the frame's height.
X_AXIS_END = (CARD_CENTRE[0] + FORMAT_SIZE[1] / 2.0, CARD_CENTRE[1])
CARD_HALF_HEIGHT_WORLD = 2.025
HANDLE_SEARCH_PX = 30
HANDLE_WINDOW = 4
HANDLE_MIN_PIXELS = 10
DRAG_STEPS = 8
TRANSLATE_DRAGS_PX = (80.0, 50.0)
ROTATE_DEG = 20.0
ROTATE_TOL_DEG = 1.0
SCALE_TO = 0.8
SCALE_TOL = 0.03
VALUE_TOL = 1e-6
# The square's control point at canonical (SQUARE x + half, SQUARE y - half).
EDIT_POINT = 1
EDIT_DRAG_PX = (-40.0, 0.0)
# The drawn control point is where the drawn right and bottom edges meet, each sampled at these fractions
# of the side away from the corner: next to the corner the feather bar and tangent handles cross the edges.
CORNER_SAMPLE_FRACTIONS = (0.5, 0.25)
CORNER_MAX_PX = 80.0
CORNER_POINT_PX = 3

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, Q_ARG
    from PySide6.QtGui import QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report
    import knob_edit_common as kec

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

    def mouse(kind, wx, wy, button, buttons, mods=Qt.NoModifier):
        QApplication.sendEvent(held["gl"], QMouseEvent(kind, QPointF(wx, wy), button, buttons, mods))
        QApplication.processEvents()

    def key(k, mods=Qt.NoModifier):
        QApplication.sendEvent(held["gl"], QKeyEvent(QEvent.KeyPress, k, mods))
        QApplication.sendEvent(held["gl"], QKeyEvent(QEvent.KeyRelease, k, mods))
        QApplication.processEvents()

    def drag(path, mods=Qt.NoModifier):
        """Presses at the first widget point of path, moves through the rest and releases at the last."""
        activate()
        mouse(QEvent.MouseButtonPress, path[0][0], path[0][1], Qt.LeftButton, Qt.LeftButton, mods)
        for p in path[1:]:
            mouse(QEvent.MouseMove, p[0], p[1], Qt.NoButton, Qt.LeftButton, mods)
        mouse(QEvent.MouseButtonRelease, path[-1][0], path[-1][1], Qt.LeftButton, Qt.NoButton, mods)

    def straight(a, b):
        return [(a[0] + (b[0] - a[0]) * i / DRAG_STEPS, a[1] + (b[1] - a[1]) * i / DRAG_STEPS) for i in range(DRAG_STEPS + 1)]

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

    def seek(frame):
        held["pyviewer"].seek(int(frame))
        QApplication.processEvents()

    def destroy_case():
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.close_all_panels()
        for node in reversed(held.pop("nodes", [])):
            node.destroy()
        held.pop("shapes", None)
        QApplication.processEvents()

    def widget_with_tip(class_name, needle):
        for w in gt.widgets_of(class_name):
            try:
                if w.isVisible() and needle in (w.toolTip() or ""):
                    return w
            except RuntimeError:
                continue
        return None

    def viewer_tab():
        w = held["gl"]
        while w is not None and gt.class_name(w) != "ViewerTab":
            w = w.parentWidget()
        return w

    def viewer_button(label):
        """The viewer toolbar's button for the knob labelled label. Natron's Button declares no Q_OBJECT, so
        its class name is QPushButton; an icon button's viewer tooltip starts with the bold label."""
        tab = viewer_tab()
        needle = "<b>%s</b>" % label
        for w in gt.widgets_of("QPushButton"):
            try:
                if w.isVisible() and needle in (w.toolTip() or "") and (tab is None or tab.isAncestorOf(w)):
                    return w
            except RuntimeError:
                continue
        return None

    def select_tool(tool_id):
        """Triggers the viewer toolbar action of tool_id, whose data is [tool group, tool]. Not the tool's
        shortcut: pressed again, a shortcut cycles to the group's next tool."""
        for button in gt.widgets_of("ViewerToolButton"):
            try:
                actions = button.actions()
            except RuntimeError:
                continue
            for action in actions:
                data = action.data()
                if data and len(data) == 2 and str(data[1]) == tool_id:
                    action.trigger()
                    QApplication.processEvents()
                    return True
        return False

    def choose(combo, text):
        items = [str(i) for i in (combo.property("natronItems") or [])]
        for index, item in enumerate(items):
            if text.lower() in item.lower():
                QMetaObject.invokeMethod(combo, "setCurrentIndex", Q_ARG(int, index))
                QApplication.processEvents()
                return True
        return False

    def undo(name):
        """The node panel's Undo button: the stack the overlay's knob edits are pushed to."""
        panel = kec.panel_of(name)
        if not check(panel is not None, "found the settings panel of %s to undo in" % name):
            return
        QMetaObject.invokeMethod(panel, "onUndoClicked")
        QApplication.processEvents()

    # ---- pixels ----------------------------------------------------------------------------

    def grab():
        QApplication.processEvents()
        gl = held["gl"]
        origin = gl.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()

    def overlay_weight(c):
        return c.red() + c.green() - 2 * min(c.red(), c.green(), c.blue())

    def overlay_pixel_count(img):
        """Overlay-coloured pixels, leaving out the bottom left corner, where the viewer writes "Overlays
        off" in red with the overlays hidden."""
        n = 0
        for y in range(0, img.height(), 2):
            for x in range(0, img.width(), 2):
                if x < OFF_TEXT_SIZE[0] and y >= img.height() - OFF_TEXT_SIZE[1]:
                    continue
                if overlay_weight(img.pixelColor(x, y)) > 60:
                    n += 1
        return n

    def cue_visible(img):
        """The yellow "Overlay mapping pending" text at the viewer's bottom left, colour (200, 200, 0)."""
        for y in range(max(0, img.height() - 80), img.height()):
            for x in range(0, min(img.width(), 360)):
                c = img.pixelColor(x, y)
                if c.red() > 150 and c.green() > 150 and c.blue() < 70 and abs(c.red() - c.green()) < 40:
                    return True
        return False

    def toggle_overlays():
        QMetaObject.invokeMethod(held["gl"], "toggleOverlays")
        QApplication.processEvents()

    def edge_crossing(img, y, x_expected):
        """Sub-pixel x where blue falls through BLUE_MIN going right along row y, nearest x_expected."""
        x0 = max(1, int(x_expected) - EDGE_WINDOW)
        x1 = min(img.width() - 1, int(x_expected) + EDGE_WINDOW)
        best = None
        for x in range(x0, x1):
            b0 = img.pixelColor(x - 1, y).blue()
            b1 = img.pixelColor(x, y).blue()
            if b0 >= BLUE_MIN > b1:
                crossing = (x - 1 + 0.5) + (b0 - BLUE_MIN) / float(b0 - b1)
                if best is None or abs(crossing - x_expected) < abs(best - x_expected):
                    best = crossing
        return best

    def overlay_crossing(img, y, x_expected):
        """Weighted centre in x of the overlay cluster nearest x_expected along row y, or None."""
        x0 = max(0, int(x_expected) - EDGE_WINDOW)
        x1 = min(img.width(), int(x_expected) + EDGE_WINDOW)
        clusters = []
        current = []
        for x in range(x0, x1):
            w = overlay_weight(img.pixelColor(x, y))
            if w > 30:
                current.append((x + 0.5, float(w)))
            elif current:
                clusters.append(current)
                current = []
        if current:
            clusters.append(current)
        best = None
        for cl in clusters:
            total = sum(w for _, w in cl)
            centre = sum(x * w for x, w in cl) / total
            if best is None or abs(centre - x_expected) < abs(best - x_expected):
                best = centre
        return best

    def overlay_crossing_in_column(img, x, y_expected):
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

    def line_intersection(p1, p2, q1, q2):
        """Where the line through p1 and p2 meets the line through q1 and q2, or None if they are parallel."""
        d1 = (p2[0] - p1[0], p2[1] - p1[1])
        d2 = (q2[0] - q1[0], q2[1] - q1[1])
        den = d1[0] * d2[1] - d1[1] * d2[0]
        if abs(den) < 1e-9:
            return None
        t = ((q1[0] - p1[0]) * d2[1] - (q1[1] - p1[1]) * d2[0]) / den
        return (p1[0] + t * d1[0], p1[1] + t * d1[1])

    def drawn_bottom_right(img, mid_row, right_x, unwarped):
        """Widget point where the overlay draws the square's bottom right control point: the meeting point of
        the drawn right edge, crossing row mid_row (half a side above the corner) at right_x, and the drawn
        bottom edge. A held mapping is a homography, so the drawn edges stay straight. unwarped is the
        corner's matrix-only widget point."""
        side = 2.0 * SQUARE[2] * abs(mapping()[2])
        near_row = int(round(unwarped[1] - CORNER_SAMPLE_FRACTIONS[1] * side))
        near_x = overlay_crossing(img, near_row, right_x)
        bottom_cols = [int(round(right_x - f * side)) for f in CORNER_SAMPLE_FRACTIONS]
        bottom_ys = [overlay_crossing_in_column(img, c, unwarped[1]) for c in bottom_cols]
        if near_x is None or None in bottom_ys:
            return None
        return line_intersection((right_x, mid_row + 0.5), (near_x, near_row + 0.5),
                                 (bottom_cols[0] + 0.5, bottom_ys[0]), (bottom_cols[1] + 0.5, bottom_ys[1]))

    def overlay_near(img, p, radius):
        cx, cy = int(p[0]), int(p[1])
        for y in range(max(0, cy - radius), min(img.height(), cy + radius + 1)):
            for x in range(max(0, cx - radius), min(img.width(), cx + radius + 1)):
                if overlay_weight(img.pixelColor(x, y)) > 30:
                    return True
        return False

    def shape_keys(shape):
        return sorted(float(k) for k in shape.getKeyframes())

    def changed_pixels(a, b):
        n = 0
        for y in range(0, min(a.height(), b.height()), 2):
            for x in range(0, min(a.width(), b.width()), 2):
                ca, cb = a.pixelColor(x, y), b.pixelColor(x, y)
                if max(abs(ca.red() - cb.red()), abs(ca.green() - cb.green()), abs(ca.blue() - cb.blue())) > DIFF_MIN:
                    n += 1
        return n

    def is_red_handle(c):
        return c.red() > 200 and c.green() < 120 and c.blue() < 120

    def red_handle_near(img, near):
        """Centre of the densest HANDLE_WINDOW-radius block of X-axis red pixels near `near`: the handle
        circle and the arrow head at the axis end are denser than the axis line."""
        cx, cy = int(round(near[0])), int(round(near[1]))
        red = set()
        for y in range(max(0, cy - HANDLE_SEARCH_PX), min(img.height(), cy + HANDLE_SEARCH_PX)):
            for x in range(max(0, cx - HANDLE_SEARCH_PX), min(img.width(), cx + HANDLE_SEARCH_PX)):
                if is_red_handle(img.pixelColor(x, y)):
                    red.add((x, y))
        best, best_count = None, 0
        for (x, y) in red:
            block = [(i, j) for i in range(x - HANDLE_WINDOW, x + HANDLE_WINDOW + 1)
                     for j in range(y - HANDLE_WINDOW, y + HANDLE_WINDOW + 1) if (i, j) in red]
            if len(block) > best_count:
                best, best_count = block, len(block)
        if best is None or best_count < HANDLE_MIN_PIXELS:
            return None
        return (sum(i + 0.5 for i, _ in best) / len(best), sum(j + 0.5 for _, j in best) / len(best))

    # ---- scene -----------------------------------------------------------------------------

    def build(roto_panel, card_panel):
        """The graph at frame 1. Returns (roto, card, square shape)."""
        seek(1)
        checker = create("CheckerBoard")
        for name, colour in (("color0", DARK_BLUE), ("color1", LIGHT_BLUE), ("color2", DARK_BLUE), ("color3", LIGHT_BLUE)):
            param(checker, name).set(*colour)
        param(checker, "lineWidth").set(0.0)
        param(checker, "centerlineWidth").set(0.0)
        roto = create("Roto", roto_panel)
        connect(roto, 0, checker)
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "the Roto node has a roto context")
        ax, ay, half = SQUARE
        pts = [(ax - half, ay - half), (ax + half, ay - half), (ax + half, ay + half), (ax - half, ay + half)]
        bez = ctx.createBezier(pts[0][0], pts[0][1], 1)
        gt.require(bez is not None, "createBezier made a curve")
        for p in pts[1:]:
            bez.addControlPoint(p[0], p[1])
        bez.setCurveFinished(True)
        held.setdefault("shapes", []).append(bez)
        premult = create("Premult")
        connect(premult, 0, roto)

        camera = create("USDCamera")
        rotate = param(camera, "rotate")
        rotate.setValueAtTime(0.0, 1, 1)
        rotate.setValueAtTime(PAN_DEG, PAN_FRAME, 1)

        card = create("CardProject25D", card_panel)
        connect(card, 0, premult)
        connect(card, 1, camera)
        param(card, "projectionFrame").set(1.0)
        param(card, "placeInFrontOfCamera").trigger()
        QApplication.processEvents()
        t = param(card, "translate")
        report("NOTE placed card: translate (%.3f, %.3f, %.3f), card %.3f x %.3f"
               % (t.getValue(0), t.getValue(1), t.getValue(2), param(card, "cardWidth").getValue(), param(card, "cardHeight").getValue()))
        show(card)
        return roto, card, bez

    def wait_cue_clear(label):
        def clear():
            return not cue_visible(grab())
        ok = yield ("until", clear, CUE_CLEAR_TIMEOUT_S)
        check(ok, "%s: the Overlay mapping pending cue clears" % label)
        yield ("sleep", SETTLE_MS)

    # ---- the Roto and Frame Hold case --------------------------------------------------------

    def roto_hold_case():
        label = "roto-hold"
        gt.section(label)
        roto, card, shape = build(True, False)
        check(param(card, "holdSource").getValue(), "%s: Hold Source is on by default" % label)
        seek(PAN_FRAME)
        yield ("sleep", RENDER_MS)
        activate()
        key(Qt.Key_Q)
        yield from wait_cue_clear(label)
        gt.shot("m437_roto_hold.png")

        ax, ay, half = SQUARE
        source_edge = to_widget(ax + half, ay)
        row = int(round(source_edge[1]))
        with_overlay = grab()
        drawn_pixels = overlay_pixel_count(with_overlay)
        check(drawn_pixels >= OVERLAY_MIN, "%s: the Roto overlay is drawn (%d overlay pixels)" % (label, drawn_pixels))
        drawn_edge = overlay_crossing(with_overlay, row, source_edge[0])
        toggle_overlays()
        yield ("sleep", SETTLE_MS)
        held_render = grab()
        rendered_edge = edge_crossing(held_render, row, source_edge[0])
        check(drawn_edge is not None and rendered_edge is not None,
              "%s: found the drawn right edge (%r) and the rendered one (%r) in row %d" % (label, drawn_edge, rendered_edge, row))
        if drawn_edge is not None and rendered_edge is not None:
            check(abs(rendered_edge - source_edge[0]) >= WARP_MIN_PX,
                  "%s: the pan moves the rendered edge %.1f px from the Source's (at least %g)"
                  % (label, abs(rendered_edge - source_edge[0]), WARP_MIN_PX))
            check(abs(drawn_edge - rendered_edge) <= EDGE_TOL_PX,
                  "%s: the drawn right edge is at x = %.2f and the rendered edge at x = %.2f (within %g px; Source x = %.2f)"
                  % (label, drawn_edge, rendered_edge, EDGE_TOL_PX, source_edge[0]))

        gt.section("frame-hold")
        param(card, "frameHold").set(False)

        def edge_back():
            edge = edge_crossing(grab(), row, source_edge[0])
            return edge is not None and abs(edge - source_edge[0]) <= EDGE_TOL_PX

        yield ("until", edge_back, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        followed = grab()
        gt.shot("m437_hold_off.png")
        changed = changed_pixels(held_render, followed)
        check(changed >= HOLD_CHANGED_MIN, "frame-hold: turning Frame Hold off changes the output (%d sampled pixels differ)" % changed)
        followed_edge = edge_crossing(followed, row, source_edge[0])
        check(followed_edge is not None and abs(followed_edge - source_edge[0]) <= EDGE_TOL_PX,
              "frame-hold: with the projecting camera following the frame the edge is back on the Source's (x = %r, Source x = %.2f)"
              % (followed_edge, source_edge[0]))
        toggle_overlays()
        yield ("sleep", SETTLE_MS)

        yield from roto_hold_edit(roto, card, shape, source_edge, row)

    def roto_hold_edit(roto, card, shape, source_edge, row):
        """At PAN_FRAME with the overlay held: a point drag and a toolbar key act at the projection frame."""
        label = "roto-hold-edit"
        gt.section(label)
        param(card, "frameHold").set(True)
        toggle_overlays()

        def edge_warped():
            edge = edge_crossing(grab(), row, source_edge[0])
            return edge is not None and abs(edge - source_edge[0]) >= WARP_MIN_PX

        ok = yield ("until", edge_warped, POLL_TIMEOUT_S)
        check(ok, "%s: Frame Hold back on warps the render again" % label)
        toggle_overlays()
        yield from wait_cue_clear(label)

        check(select_tool("SelectAllTool"), "%s: the Roto Select All tool is active for the drag" % label)
        yield ("sleep", SETTLE_MS)
        before = grab()
        drawn_edge = overlay_crossing(before, row, source_edge[0])
        point = shape.getControlPointPosition(EDIT_POINT, 1)
        unwarped = to_widget(point[0], point[1])
        corner = drawn_bottom_right(before, row, drawn_edge, unwarped) if drawn_edge is not None else None
        if not check(corner is not None, "%s: found where the drawn right edge (%r) meets the drawn bottom edge"
                     % (label, drawn_edge)):
            return
        report("NOTE %s: control point drawn at (%.1f, %.1f), unwarped at (%.1f, %.1f)"
               % (label, corner[0], corner[1], unwarped[0], unwarped[1]))
        offset = math.hypot(corner[0] - unwarped[0], corner[1] - unwarped[1])
        check(offset <= CORNER_MAX_PX, "%s: the drawn control point is %.1f px from its unwarped place (at most %g)"
              % (label, offset, CORNER_MAX_PX))
        check(overlay_near(before, corner, CORNER_POINT_PX),
              "%s: the overlay draws the control point at (%.1f, %.1f)" % (label, corner[0], corner[1]))

        keys_before = shape_keys(shape)
        report("NOTE %s: shape keys before the drag %r" % (label, keys_before))
        end = (corner[0] + EDIT_DRAG_PX[0], corner[1] + EDIT_DRAG_PX[1])
        drag(straight(corner, end))
        yield ("sleep", RENDER_MS)

        keys = shape_keys(shape)
        check(1.0 in keys, "%s: the drag at frame %d keyed the projection frame 1: %r" % (label, PAN_FRAME, keys))
        check(float(PAN_FRAME) not in keys, "%s: the drag left frame %d unkeyed: %r" % (label, PAN_FRAME, keys))
        moved = shape.getControlPointPosition(EDIT_POINT, 1)
        dx, dy = moved[0] - point[0], moved[1] - point[1]
        expected_dx = EDIT_DRAG_PX[0] / mapping()[2]
        check(dx <= 0.5 * expected_dx and abs(dy) <= 0.5 * abs(expected_dx),
              "%s: the point moved (%.2f, %.2f) at frame 1, the way the drag went (about %.2f in x)" % (label, dx, dy, expected_dx))

        yield from wait_cue_clear(label)
        after = grab()
        gt.shot("m437_roto_hold_edit.png")
        followed = overlay_crossing(after, row, drawn_edge + EDIT_DRAG_PX[0] / 2.0)
        check(followed is not None and followed <= drawn_edge - abs(EDIT_DRAG_PX[0]) / 4.0,
              "%s: the drawn right edge followed the point to x = %r (was %.2f)" % (label, followed, drawn_edge))

        undo(roto.getScriptName())
        yield ("sleep", SETTLE_MS)
        restored = shape.getControlPointPosition(EDIT_POINT, 1)
        check(shape_keys(shape) == keys_before, "%s: one undo takes the drag's key back: %r" % (label, shape_keys(shape)))
        check(abs(restored[0] - point[0]) <= VALUE_TOL and abs(restored[1] - point[1]) <= VALUE_TOL,
              "%s: one undo puts the point back at frame 1: (%.4f, %.4f), was (%.4f, %.4f)"
              % (label, restored[0], restored[1], point[0], point[1]))

        # The shape is keyed at frame 1 already, so an Add Keyframe click alone could not tell a key at the
        # projection frame from no key at all: Remove Keyframe takes frame 1's key off first.
        label = "roto-hold-toolbar-key"
        gt.section(label)
        param(roto, "selectAllAction").trigger()
        QApplication.processEvents()
        remove_key = viewer_button("Remove Keyframe")
        add_key = viewer_button("Add Keyframe")
        if not check(remove_key is not None and add_key is not None,
                     "%s: found the viewer toolbar's Remove Keyframe (%r) and Add Keyframe (%r) buttons" % (label, remove_key, add_key)):
            return
        check(shape_keys(shape) == [1.0], "%s: the shape is keyed at frame 1 only before the clicks: %r" % (label, shape_keys(shape)))
        activate()
        QTest.mouseClick(remove_key, Qt.LeftButton)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        removed_keys = shape_keys(shape)
        check(1.0 not in removed_keys,
              "%s: the Remove Keyframe click at frame %d removed the projection frame 1's key: %r" % (label, PAN_FRAME, removed_keys))
        activate()
        QTest.mouseClick(add_key, Qt.LeftButton)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        keys = shape_keys(shape)
        check(1.0 in keys, "%s: the Add Keyframe click at frame %d keyed the projection frame 1: %r" % (label, PAN_FRAME, keys))
        check(float(PAN_FRAME) not in keys, "%s: the Add Keyframe click left frame %d unkeyed: %r" % (label, PAN_FRAME, keys))

        undo(roto.getScriptName())
        yield ("sleep", SETTLE_MS)
        keys = shape_keys(shape)
        check(keys == removed_keys, "%s: one undo takes the Add Keyframe click back to the keys after Remove %r: %r" % (label, removed_keys, keys))
        undo(roto.getScriptName())
        yield ("sleep", SETTLE_MS)
        keys = shape_keys(shape)
        check(keys == [1.0], "%s: a second undo takes the Remove Keyframe click back to the key at frame 1: %r" % (label, keys))

    # ---- the gizmo case ------------------------------------------------------------------------

    def gizmo_case():
        label = "gizmo"
        gt.section(label)
        roto, card, shape = build(False, True)
        name = card.getScriptName()
        translate = param(card, "translate")
        rotate = param(card, "rotate")
        uniform_scale = param(card, "uniformScale")
        yield ("sleep", RENDER_MS)
        activate()

        expected = to_widget(*X_AXIS_END)
        ok = yield ("until", lambda: red_handle_near(grab(), expected) is not None, POLL_TIMEOUT_S)
        gt.require(ok, "%s: the X axis handle is drawn near (%.0f, %.0f) once the camera arrives" % (label, expected[0], expected[1]))
        gt.shot("m437_gizmo.png")
        x_end = red_handle_near(grab(), expected)
        report("NOTE %s: X axis handle drawn at (%.1f, %.1f), expected (%.1f, %.1f)" % (label, x_end[0], x_end[1], expected[0], expected[1]))
        ox, oy, sx, sy = mapping()

        # Translate: two separate drags along the X axis, which points right on screen.
        x0 = translate.getValue(0)
        first_end = (x_end[0] + TRANSLATE_DRAGS_PX[0], x_end[1])
        drag(straight(x_end, first_end))
        yield ("sleep", SETTLE_MS)
        x1 = translate.getValue(0)
        world_per_px = CARD_HALF_HEIGHT_WORLD / (FORMAT_SIZE[1] / 2.0 * abs(sx))
        report("NOTE %s: the first drag moved Translate X from %.4f to %.4f (about %.4f expected)"
               % (label, x0, x1, x0 + TRANSLATE_DRAGS_PX[0] * world_per_px))
        check(x1 > x0 + 0.5 * TRANSLATE_DRAGS_PX[0] * world_per_px, "%s: dragging the X axis raises Translate X (%.4f to %.4f)" % (label, x0, x1))
        second_end = (first_end[0] + TRANSLATE_DRAGS_PX[1], first_end[1])
        drag(straight(first_end, second_end))
        yield ("sleep", SETTLE_MS)
        x2 = translate.getValue(0)
        check(x2 > x1, "%s: a second drag raises Translate X again (%.4f to %.4f)" % (label, x1, x2))
        gt.shot("m437_gizmo_translate.png")
        undo(name)
        yield ("sleep", SETTLE_MS)
        check(abs(translate.getValue(0) - x1) <= VALUE_TOL,
              "%s: one undo takes back the whole second drag only (Translate X %.4f, after the first drag %.4f)"
              % (label, translate.getValue(0), x1))
        undo(name)
        yield ("sleep", SETTLE_MS)
        check(abs(translate.getValue(0) - x0) <= VALUE_TOL,
              "%s: a second undo takes back the first drag (Translate X %.4f, was %.4f)" % (label, translate.getValue(0), x0))

        # Rotate: Ctrl-drag the X axis handle round the card centre, in canonical space so the angle is exact.
        r0 = [rotate.getValue(d) for d in range(3)]
        start = to_canonical(*x_end)
        radius = math.hypot(start[0] - CARD_CENTRE[0], start[1] - CARD_CENTRE[1])
        a0 = math.atan2(start[1] - CARD_CENTRE[1], start[0] - CARD_CENTRE[0])
        arc = []
        for i in range(DRAG_STEPS + 1):
            a = a0 + math.radians(ROTATE_DEG) * i / DRAG_STEPS
            arc.append(to_widget(CARD_CENTRE[0] + radius * math.cos(a), CARD_CENTRE[1] + radius * math.sin(a)))
        drag(arc, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        gt.shot("m437_gizmo_rotate.png")
        r1 = [rotate.getValue(d) for d in range(3)]
        report("NOTE %s: Ctrl-drag turned Rotate from (%.3f, %.3f, %.3f) to (%.3f, %.3f, %.3f)" % ((label,) + tuple(r0) + tuple(r1)))
        check(abs(abs(r1[0] - r0[0]) - ROTATE_DEG) <= ROTATE_TOL_DEG,
              "%s: the Ctrl-drag turns Rotate X by the %g degrees swept (by %.3f)" % (label, ROTATE_DEG, r1[0] - r0[0]))
        check(abs(r1[1] - r0[1]) <= VALUE_TOL and abs(r1[2] - r0[2]) <= VALUE_TOL, "%s: the Ctrl-drag leaves Rotate Y and Z alone" % label)
        check(abs(translate.getValue(0) - x0) <= VALUE_TOL, "%s: the Ctrl-drag does not translate" % label)
        undo(name)
        yield ("sleep", SETTLE_MS)
        check(abs(rotate.getValue(0) - r0[0]) <= VALUE_TOL, "%s: one undo takes back the rotation (Rotate X %.4f)" % (label, rotate.getValue(0)))

        # Scale: the top right corner handle towards the centre, to SCALE_TO of its distance.
        s0 = uniform_scale.getValue()
        corner = to_widget(*CARD_CORNER)
        centre = to_widget(*CARD_CENTRE)
        target = (centre[0] + (corner[0] - centre[0]) * SCALE_TO, centre[1] + (corner[1] - centre[1]) * SCALE_TO)
        drag(straight(corner, target))
        yield ("sleep", SETTLE_MS)
        gt.shot("m437_gizmo_scale.png")
        s1 = uniform_scale.getValue()
        check(abs(s1 - s0 * SCALE_TO) <= SCALE_TOL,
              "%s: dragging the corner sets Uniform Scale to %.3f (expected %.3f)" % (label, s1, s0 * SCALE_TO))
        undo(name)
        yield ("sleep", SETTLE_MS)
        check(abs(uniform_scale.getValue() - s0) <= VALUE_TOL,
              "%s: one undo takes back the scale (Uniform Scale %.4f)" % (label, uniform_scale.getValue()))

    # ---- driver ------------------------------------------------------------------------------

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        gt.close_all_panels()
        gt.section("setup")
        app.getProjectParam("frameRange").set(1, LAST_FRAME)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        held["viewer"] = viewer
        probe = create("Constant")
        show(probe)
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        gt.require(ok, "a viewer is up")
        held["gl"] = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()][0]
        held["pyviewer"] = app.getViewer(viewer.getScriptName())
        gt.require(held["pyviewer"] is not None, "the viewer has a Python handle")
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

        yield from roto_hold_case()
        destroy_case()
        yield ("sleep", SETTLE_MS)
        yield from gizmo_case()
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
