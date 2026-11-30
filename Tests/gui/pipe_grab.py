"""Checks the node graph pipe preferences: Pipe Width sets the pen of every pipe, connected or not,
Disconnected Arrow Length and Output Stub Length set where a dangling input and an output stub end,
and the grab radii grow with the width (16 / 32 viewport pixels for a connected / dangling pipe at
the default width 4) but never shrink below 10 / 18, nor below half the arrowhead's width. Arrowhead
Width and Arrowhead Length size the heads in pipe widths (5.5 and 5 by default). Output Style draws an
output that feeds nothing as an arrow stub, or any output as a nub, a half circle under the node (the
default), which is grabbed to drag a connection like the stub; on a node that already feeds another,
the nub adds a connection and leaves the existing one. In the Nub style every pipe a node feeds
leaves from the nub's centre. A Dot has no nub: hovering it shows a ring around its disk, a drag
from the ring pulls a new pipe and a drag from the disk moves the Dot, whose pipes leave from its
centre and are drawn under the ring. The ring is open over 30% of the circle facing the Dot's input
pipe, where a press picks the input pipe up; the opening follows the input as it moves. With the
Dot Output Handle preference at Dangling Arrow, a Dot has no ring but an output arrow hanging under
it, always shown, and a drag from it pulls a new pipe. Selecting a Dot leaves its pipes in their normal colour, and a
press on the arrowhead of a Dot's input grabs it, selected or not, to re-route or disconnect it.
With no button down, the pipe a click would pick up is highlighted.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/pipe-grab/out Tests/gui/run-gui-test.sh Tests/gui/pipe_grab.py build/fast/App/Natron
Shots (the node graph viewport): pipe-grab-nub-geometry.png, pipe-grab-nub.png and pipe-grab-arrow.png
(the two output styles), pipe-grab-defaults.png and pipe-grab-defaults-zoom2.png (every pipe
preference at its default: a Blur feeding two others through its nub, their unconnected outputs'
nubs and the pipes' arrow heads), pipe-grab-nub-hover.png (a connected output's nub highlighted
under the cursor), pipe-grab-hover.png (a dangling input highlighted under the cursor),
pipe-grab-dot.png and pipe-grab-dot-ring.png (a Dot without and with the pointer on it),
pipe-grab-dot-selected.png (a selected Dot, its pipes in their normal colour),
pipe-grab-dot-ring-gap.png (a Dot's hovered ring, open towards its input),
pipe-grab-dot-dangling-arrow.png (a Dot with the Dangling Arrow handle).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 280
SETTLE_MS = 400
LINE_ITEM_TYPE = 6
# Pipe ends are laid out from the node's outline, which can sit a pixel or two off getSize().
POSITION_TOLERANCE = 3.0
DEFAULTS = {"pipeWidth": 4, "disconnectedArrowLength": 35, "outputStubLength": 20,
            "arrowheadWidth": 5.5, "arrowheadLength": 5}
LABELS = {"pipeWidth": "Pipe Width", "disconnectedArrowLength": "Disconnected Arrow Length",
          "outputStubLength": "Output Stub Length", "outputStyle": "Output Style",
          "arrowheadWidth": "Arrowhead Width", "arrowheadLength": "Arrowhead Length",
          "dotOutputHandle": "Dot Output Handle"}
OUTPUT_STYLE_ARROW = 0
OUTPUT_STYLE_NUB = 1
OUTPUT_STYLE_IDS = ["arrow", "nub"]
DOT_HANDLE_RING = 0
DOT_HANDLE_DANGLING_ARROW = 1
DOT_HANDLE_IDS = ["ring", "danglingArrow"]
# Edge.h kDotRingGapFraction: the ring is open over this much of the circle, centred on the input.
DOT_RING_GAP_FRACTION = 0.3
# Edge.cpp: the nub's radius is 0.6 of the Output Stub Length.
NUB_RADIUS = 0.6 * DEFAULTS["outputStubLength"]
GRAB_RADIUS_DEFAULT = 16.0
DANGLING_RADIUS_DEFAULT = 32.0
# Edge.cpp: an arrow head is Arrowhead Width pipe widths across its base and Arrowhead Length pipe
# widths long; its bounds are padded a pixel each side.
ARROW_HEAD_WIDTH_DEFAULT = DEFAULTS["arrowheadWidth"] * DEFAULTS["pipeWidth"]
# Edge.cpp ARROW_OFFSET: the head's tip stops this far short of the node it points at.
ARROW_OFFSET = 3.0
# DotGui.cpp DOT_GUI_DIAMETER; a Dot cannot be resized, so getSize() can report 0 x 0.
DOT_DIAMETER = 15.0
# Edge.cpp DOT_RING_GAP: between the disk and the inner edge of the ring.
DOT_RING_GAP = 6.0
# DotGui.cpp: the selection indicator reaches NATRON_STATE_INDICATOR_OFFSET past the disk.
DOT_INDICATOR_RADIUS = DOT_DIAMETER / 2.0 + 5.0
GRAB_RADIUS_MIN = 10.0
DANGLING_RADIUS_MIN = 18.0
# Edge::kHoverHighlightDataKey
HOVER_DATA_KEY = 0
DRAG_OFFSET = (-120, 0)

try:
    import faulthandler
    import math

    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    settings = NatronEngine.natron.getSettings()

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    # Looked up afresh after every event pass: a child wrapper does not survive processEvents().
    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def create(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def centre(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return (x + w / 2.0, y + h / 2.0)

    def set_pref(name, value):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def pipes():
        """(p1, p2, pen width) in scene coordinates for every visible pipe in the node graph view."""
        graph = root_graph()
        if graph is None:
            return []
        out = []
        try:
            items = list(graph.items())
        except RuntimeError:
            return out
        for it in items:
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                out.append(((p1.x(), p1.y()), (p2.x(), p2.y()), it.pen().widthF()))
            except RuntimeError:
                continue
        return out

    def near(a, b, tol=POSITION_TOLERANCE):
        return abs(a[0] - b[0]) <= tol and abs(a[1] - b[1]) <= tol

    def dangling_input(node):
        """The upward input arrow of node, as (node end, free end), or None."""
        c = centre(node)
        for p1, p2, _ in pipes():
            if near(p1, c) and abs(p2[0] - p1[0]) < 1.0 and p2[1] < p1[1]:
                return (p1, p2)
        return None

    def bottom_centre(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return (x + w / 2.0, y + h)

    def output_stub(node):
        """The output stub of node, as (free end, node end), or None. The node end is the node's
        centre in the Arrow style and the nub's centre, the middle of the bottom edge, in the Nub
        style."""
        for p1, p2, _ in pipes():
            if (near(p2, centre(node)) or near(p2, bottom_centre(node))) and abs(p2[0] - p1[0]) < 1.0 and p1[1] > p2[1]:
                return (p1, p2)
        return None

    def dangling_extent(node):
        """The boundingRect height of the upward dangling input of node (line pad plus arrow head), or None."""
        graph = root_graph()
        c = centre(node)
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p1.x(), p1.y()), c) and abs(p2.x() - p1.x()) < 1.0 and p2.y() < p1.y():
                    return it.boundingRect().height()
            except RuntimeError:
                continue
        return None

    def dangling_input_hovered(node):
        """Whether the upward dangling input of node is hover-highlighted, or None if it is not shown."""
        graph = root_graph()
        c = centre(node)
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p1.x(), p1.y()), c) and abs(p2.x() - p1.x()) < 1.0 and p2.y() < p1.y():
                    return bool(it.data(HOVER_DATA_KEY))
            except RuntimeError:
                continue
        return None

    def nub_hovered(node):
        """Whether the output nub of node is hover-highlighted, or None if no nub is shown. Told apart
        from a pipe the node feeds straight down by its free end, NUB_RADIUS below the node."""
        graph = root_graph()
        c = bottom_centre(node)
        free = (c[0], c[1] + NUB_RADIUS)
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p2.x(), p2.y()), c) and near((p1.x(), p1.y()), free):
                    return bool(it.data(HOVER_DATA_KEY))
            except RuntimeError:
                continue
        return None

    def pipe_bounds_width(src, dst, tol):
        """The boundingRect width of the pipe item from src into dst, or None."""
        graph = root_graph()
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p2.x(), p2.y()), centre(src), tol) and near((p1.x(), p1.y()), centre(dst), tol):
                    return it.boundingRect().width()
            except RuntimeError:
                continue
        return None

    def pipe_item(src_end, dst, tol):
        """The pipe item into dst whose source end is within tol of the scene point src_end, or None.
        The pipe's destination end lies on dst's outline, so it is tested against the outline's reach
        from dst's centre (half the larger side) rather than a fixed height."""
        graph = root_graph()
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p2.x(), p2.y()), src_end, tol) and near((p1.x(), p1.y()), centre(dst), max(dst.getSize()) / 2.0 + tol):
                    return it
            except RuntimeError:
                continue
        return None

    def head_contains(item, along, across):
        """Whether the item's shape (pipe and arrow head) holds the scene point along px back from the
        head's tip and across px to the side of the pipe's axis."""
        line = item.line()
        p1 = item.mapToScene(line.p1())
        p2 = item.mapToScene(line.p2())
        dx, dy = p2.x() - p1.x(), p2.y() - p1.y()
        n = (dx * dx + dy * dy) ** 0.5
        ux, uy = dx / n, dy / n
        t = ARROW_OFFSET + along
        pt = QPointF(p1.x() + ux * t - uy * across, p1.y() + uy * t + ux * across)
        return item.shape().contains(item.mapFromScene(pt))

    def dot_centre(dot):
        x, y = dot.getPosition()
        w, h = dot.getSize()
        if w <= 0 or h <= 0:
            w, h = DOT_DIAMETER, DOT_DIAMETER
        return (x + w / 2.0, y + h / 2.0)

    def dot_ring(dot):
        """The output item of a Dot in the Nub style, a ring whose line is a point at the Dot's
        centre, or None."""
        graph = root_graph()
        c = dot_centre(dot)
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p1.x(), p1.y()), c, 1.0) and near((p2.x(), p2.y()), c, 1.0):
                    return it
            except RuntimeError:
                continue
        return None

    def line_item(p1_scene, p2_scene):
        """The visible line item from scene point p1_scene to p2_scene, or None."""
        graph = root_graph()
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p1.x(), p1.y()), p1_scene, 0.5) and near((p2.x(), p2.y()), p2_scene, 0.5):
                    return it
            except RuntimeError:
                continue
        return None

    def is_white(c):
        return c.red() >= 235 and c.green() >= 235 and c.blue() >= 235

    def whitest_pixel(scene_pt):
        """The whitest pixel of the node graph viewport within a pixel of the scene point."""
        image = root_graph().viewport().grab().toImage()
        dpr = image.devicePixelRatio()
        v = to_view(scene_pt)
        best = None
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                x, y = int(round((v[0] + dx) * dpr)), int(round((v[1] + dy) * dpr))
                if 0 <= x < image.width() and 0 <= y < image.height():
                    c = image.pixelColor(x, y)
                    if best is None or min(c.red(), c.green(), c.blue()) > min(best.red(), best.green(), best.blue()):
                        best = c
        return best

    def dot_input_pipe(dot):
        """The pipe into a Dot's input as (item, dst end, src end), or None. The Dot's own pipes and
        ring have their source end at its centre."""
        c = dot_centre(dot)
        reach = DOT_DIAMETER / 2.0 * 2 ** 0.5 + POSITION_TOLERANCE
        graph = root_graph()
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                a, b = (p1.x(), p1.y()), (p2.x(), p2.y())
                if near(a, c, reach) and not near(b, c, reach):
                    return (it, a, b)
            except RuntimeError:
                continue
        return None

    def on_head(dst_end, src_end, along):
        """The scene point on a pipe's axis along px back from its arrowhead's tip."""
        dx, dy = src_end[0] - dst_end[0], src_end[1] - dst_end[1]
        n = (dx * dx + dy * dy) ** 0.5
        t = ARROW_OFFSET + along
        return (dst_end[0] + dx / n * t, dst_end[1] + dy / n * t)

    def on_dangling_dot_head(centre_end, free_end, along):
        """The scene point on an unconnected Dot input's axis along px back from its arrowhead's
        tip. Such a pipe starts at the Dot's centre, and its head starts where the axis leaves the
        disk's bounding square."""
        dx, dy = free_end[0] - centre_end[0], free_end[1] - centre_end[1]
        n = (dx * dx + dy * dy) ** 0.5
        ux, uy = dx / n, dy / n
        to_outline = DOT_DIAMETER / 2.0 / max(abs(ux), abs(uy))
        return on_head((centre_end[0] + ux * to_outline, centre_end[1] + uy * to_outline), free_end, along)

    def polar(c, angle, radius):
        """The scene point radius from c in the direction angle (radians from +x towards +y, which
        points down the graph)."""
        return (c[0] + math.cos(angle) * radius, c[1] + math.sin(angle) * radius)

    def dot_input_hovered(dot):
        found = dot_input_pipe(dot)
        return None if found is None else bool(found[0].data(HOVER_DATA_KEY))

    def dot_dangling_arrow(dot):
        """The output arrow hanging under a Dot with the Dangling Arrow handle, as (item, free end), or
        None. It runs from the Dot's centre straight down to Output Stub Length below the disk."""
        c = dot_centre(dot)
        free = (c[0], c[1] + DOT_DIAMETER / 2.0 + DEFAULTS["outputStubLength"])
        graph = root_graph()
        for it in (list(graph.items()) if graph is not None else []):
            try:
                if it.type() != LINE_ITEM_TYPE or not it.isVisible():
                    continue
                line = it.line()
                p1 = it.mapToScene(line.p1())
                p2 = it.mapToScene(line.p2())
                if near((p1.x(), p1.y()), free) and near((p2.x(), p2.y()), c):
                    return (it, (p1.x(), p1.y()))
            except RuntimeError:
                continue
        return None

    def ring_hovered(dot):
        ring = dot_ring(dot)
        return None if ring is None else bool(ring.data(HOVER_DATA_KEY))

    def connected_pipe(src, dst, tol):
        """The pipe from src into dst, as (dst end, src end), or None."""
        for p1, p2, _ in pipes():
            if near(p2, centre(src), tol) and near(p1, centre(dst), tol):
                return (p1, p2)
        return None

    def dist_to_segment(p, a, b):
        dx, dy = b[0] - a[0], b[1] - a[1]
        l2 = dx * dx + dy * dy
        t = 0.0 if l2 == 0 else max(0.0, min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2))
        qx, qy = a[0] + t * dx, a[1] + t * dy
        return ((p[0] - qx) ** 2 + (p[1] - qy) ** 2) ** 0.5

    def send_mouse(etype, pos, button, buttons):
        graph = root_graph()
        require(graph is not None, "a visible node graph")
        QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(pos[0], pos[1]), button, buttons,
                                                             Qt.NoModifier))
        QApplication.processEvents()

    def to_view(scene_pt):
        graph = root_graph()
        p = graph.mapFromScene(QPointF(scene_pt[0], scene_pt[1]))
        return (p.x(), p.y())

    def to_scene(view_pt):
        graph = root_graph()
        p = graph.mapToScene(int(view_pt[0]), int(view_pt[1]))
        return (p.x(), p.y())

    def drag_between(press_view, target):
        """Presses at press_view, drags to target and returns the pipe ends seen at the drag's end,
        then releases there."""
        send_mouse(QEvent.MouseButtonPress, press_view, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 5):
            f = i / 4.0
            p = (press_view[0] + (target[0] - press_view[0]) * f, press_view[1] + (target[1] - press_view[1]) * f)
            send_mouse(QEvent.MouseMove, p, Qt.NoButton, Qt.LeftButton)
        target_scene = to_scene(target)
        followed = [(p1, p2) for p1, p2, _ in pipes() if near(p1, target_scene) or near(p2, target_scene)]
        send_mouse(QEvent.MouseButtonRelease, target, Qt.LeftButton, Qt.NoButton)
        return followed

    def drag_from(press_view):
        """drag_between press_view and DRAG_OFFSET from it, over empty graph."""
        return drag_between(press_view, (press_view[0] + DRAG_OFFSET[0], press_view[1] + DRAG_OFFSET[1]))

    def beside_at(seg, frac, offset):
        """The viewport point offset pixels left of the point frac along a near-vertical scene segment."""
        pt = (seg[0][0] + (seg[1][0] - seg[0][0]) * frac, seg[0][1] + (seg[1][1] - seg[0][1]) * frac)
        v = to_view(pt)
        return (v[0] - offset, v[1])

    def shoot(name):
        graph = root_graph()
        vp = graph.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def beside(seg, offset):
        """The viewport point offset pixels left of the midpoint of a vertical scene segment."""
        mid = ((seg[0][0] + seg[1][0]) / 2.0, (seg[0][1] + seg[1][1]) / 2.0)
        v = to_view(mid)
        return (v[0] - offset, v[1])

    def beside_free_end(stub_seg, offset=15, up=5):
        """The viewport point offset pixels left of a stub's free end, up pixels back along the stub.
        The midpoint of a stub lies against the node's bottom edge, where a press selects the node
        instead of grabbing the pipe."""
        v = to_view((stub_seg[0][0], stub_seg[0][1] - up))
        return (v[0] - offset, v[1])

    def nearest_pipe_px(press_view):
        p = to_scene(press_view)
        # A Dot's ring is a point, not a pipe.
        ds = [dist_to_segment(p, a, b) for a, b, _ in pipes() if not near(a, b, 0.5)]
        return min(ds) if ds else float("inf")

    def steps():
        gt.section("pipe-grab")
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active",
                "QGraphicsItem::isActive() is false in an inactive window, so presses miss the graph")

        for name, value in sorted(DEFAULTS.items()):
            p = settings.getParam(name)
            require(p is not None, "Preferences have a parameter named " + name)
            check(p.getDefaultValue() == value, "%s defaults to %g (got %g)" % (name, value, p.getDefaultValue()))
            check(p.getLabel() == LABELS[name], "%s is labelled %r (got %r)" % (name, LABELS[name], p.getLabel()))
            set_pref(name, value)
        style = settings.getParam("outputStyle")
        require(style is not None, "Preferences have a parameter named outputStyle")
        check(style.getDefaultValue() == OUTPUT_STYLE_NUB, "outputStyle defaults to Nub (got %r)" % style.getDefaultValue())
        check(style.getLabel() == LABELS["outputStyle"], "outputStyle is labelled %r (got %r)"
              % (LABELS["outputStyle"], style.getLabel()))
        options = [str(o) for o in style.getOptions()]
        check(options == OUTPUT_STYLE_IDS, "the output styles are %r (got %r)" % (OUTPUT_STYLE_IDS, options))
        set_pref("outputStyle", OUTPUT_STYLE_NUB)
        handle = settings.getParam("dotOutputHandle")
        require(handle is not None, "Preferences have a parameter named dotOutputHandle")
        check(handle.getDefaultValue() == DOT_HANDLE_RING, "dotOutputHandle defaults to Ring (got %r)" % handle.getDefaultValue())
        check(handle.getLabel() == LABELS["dotOutputHandle"], "dotOutputHandle is labelled %r (got %r)"
              % (LABELS["dotOutputHandle"], handle.getLabel()))
        options = [str(o) for o in handle.getOptions()]
        check(options == DOT_HANDLE_IDS, "the Dot output handles are %r (got %r)" % (DOT_HANDLE_IDS, options))
        handle = None
        set_pref("dotOutputHandle", DOT_HANDLE_RING)

        lone = create("Blur", 0, 0)
        src = create("Constant", 300, -200)
        dst = create("Blur", 300, 50)
        dst.connectInput(0, src)
        app.clearSelection()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        graph = root_graph()
        require(graph is not None, "a visible node graph")
        graph.resetTransform()
        lc = centre(lone)
        graph.centerOn(lc[0] + 150, lc[1])
        yield ("sleep", SETTLE_MS)
        check(abs(root_graph().transform().m11() - 1.0) < 1e-9, "the graph is at zoom 1")

        lx, ly = lone.getPosition()
        lw, lh = lone.getSize()
        inp = dangling_input(lone)
        stub = output_stub(lone)
        require(inp is not None, "the lone Blur shows an upward dangling input arrow")
        require(stub is not None, "the lone Blur shows an output stub")
        check(abs((ly - inp[1][1]) - DEFAULTS["disconnectedArrowLength"]) <= POSITION_TOLERANCE,
              "the dangling input reaches %d px above the node (free end at y %g, node top %g)"
              % (DEFAULTS["disconnectedArrowLength"], inp[1][1], ly))
        check(abs((stub[0][1] - (ly + lh)) - NUB_RADIUS) <= POSITION_TOLERANCE,
              "the output nub reaches %g px below the node (free end at y %g, node bottom %g)"
              % (NUB_RADIUS, stub[0][1], ly + lh))
        connected = [w for p1, p2, w in pipes() if near(p2, centre(src), lh) and near(p1, centre(dst), lh)]
        require(connected, "the Constant to Blur pipe is in view")
        shoot("pipe-grab-nub-geometry.png")

        set_pref("outputStyle", OUTPUT_STYLE_ARROW)
        yield ("sleep", SETTLE_MS)
        stub = output_stub(lone)
        require(stub is not None, "the lone Blur shows an output stub in the Arrow style")
        check(abs((stub[0][1] - (ly + lh)) - DEFAULTS["outputStubLength"]) <= POSITION_TOLERANCE,
              "the output stub reaches %d px below the node (free end at y %g, node bottom %g)"
              % (DEFAULTS["outputStubLength"], stub[0][1], ly + lh))

        gt.section("pipe-width")
        for width in (1, 6, DEFAULTS["pipeWidth"]):
            set_pref("pipeWidth", width)
            yield ("sleep", SETTLE_MS)
            widths = sorted(set(w for _, _, w in pipes()))
            check(widths == [float(width)], "Pipe Width %d: every pipe is drawn %d px wide (widths %r)"
                  % (width, width, widths))

        gt.section("pipe-lengths")
        before_inp, before_stub = dangling_input(lone), output_stub(lone)
        set_pref("disconnectedArrowLength", 60)
        set_pref("outputStubLength", 35)
        yield ("sleep", SETTLE_MS)
        after_inp, after_stub = dangling_input(lone), output_stub(lone)
        require(after_inp is not None and after_stub is not None, "the dangling input and output stub are still shown")
        rise = 60 - DEFAULTS["disconnectedArrowLength"]
        check(abs((before_inp[1][1] - after_inp[1][1]) - rise) < 0.5,
              "Disconnected Arrow Length %d -> 60 moves the free end %d px up (%g -> %g)"
              % (DEFAULTS["disconnectedArrowLength"], rise, before_inp[1][1], after_inp[1][1]))
        check(abs((after_stub[0][1] - before_stub[0][1]) - 15.0) < 0.5,
              "Output Stub Length 20 -> 35 moves the free end 15 px down (%g -> %g)"
              % (before_stub[0][1], after_stub[0][1]))
        set_pref("disconnectedArrowLength", DEFAULTS["disconnectedArrowLength"])
        set_pref("outputStubLength", DEFAULTS["outputStubLength"])
        yield ("sleep", SETTLE_MS)

        gt.section("grab-default-width")
        inp, stub = dangling_input(lone), output_stub(lone)
        require(inp is not None and stub is not None, "the dangling input and output stub are back")
        press = beside(inp, 15)
        report("NOTE dangling input press at %r, nearest pipe %.1f px" % (press, nearest_pipe_px(press)))
        followed = drag_from(press)
        check(any(near(a, centre(lone)) for a, _ in followed),
              "a press 15 px beside the dangling input drags it (%r)" % followed)
        yield ("sleep", SETTLE_MS)
        check(not lone.getInput(0), "dropping the dragged input over empty graph leaves it unconnected")

        stub = output_stub(lone)
        require(stub is not None, "the output stub is back after the input drag")
        press = beside_free_end(stub)
        report("NOTE output stub press at %r, nearest pipe %.1f px" % (press, nearest_pipe_px(press)))
        followed = drag_from(press)
        check(any(near(b, centre(lone)) for _, b in followed),
              "a press 15 px beside the output stub drags it (%r)" % followed)
        yield ("sleep", SETTLE_MS)

        gt.section("grab-default-radii")
        for offset, grabs in ((DANGLING_RADIUS_DEFAULT - 3, True), (DANGLING_RADIUS_DEFAULT + 4, False)):
            inp = dangling_input(lone)
            require(inp is not None, "the dangling input is shown")
            press = beside(inp, offset)
            nearest = nearest_pipe_px(press)
            report("NOTE dangling input press %g px beside, nearest pipe %.1f px" % (offset, nearest))
            if not grabs:
                require(nearest > DANGLING_RADIUS_DEFAULT, "no pipe lies within %g px of the press (nearest %.1f px)"
                        % (DANGLING_RADIUS_DEFAULT, nearest))
            followed = drag_from(press)
            dragged = any(near(a, centre(lone)) for a, _ in followed)
            check(dragged == grabs, "at width %d a press %g px beside the dangling input %s (%r)"
                  % (DEFAULTS["pipeWidth"], offset, "drags it" if grabs else "grabs nothing", followed))
            yield ("sleep", SETTLE_MS)
        for width, radius in ((DEFAULTS["pipeWidth"], GRAB_RADIUS_DEFAULT), (1, GRAB_RADIUS_MIN)):
            set_pref("pipeWidth", width)
            yield ("sleep", SETTLE_MS)
            for offset, grabs in ((radius - 3, True), (radius + 3, False)):
                pipe = connected_pipe(src, dst, lh)
                require(pipe is not None, "the Constant to Blur pipe is shown")
                press = beside_at(pipe, 0.35, offset)
                nearest = nearest_pipe_px(press)
                report("NOTE connected pipe press %g px beside, nearest pipe %.1f px" % (offset, nearest))
                if not grabs:
                    require(nearest > radius, "no pipe lies within %g px of the press (nearest %.1f px)"
                            % (radius, nearest))
                followed = drag_from(press)
                dragged = any(near(a, centre(dst), lh) for a, _ in followed)
                check(dragged == grabs, "at width %d a press %g px beside the connected pipe %s (%r)"
                      % (width, offset, "drags it" if grabs else "grabs nothing", followed))
                yield ("sleep", SETTLE_MS)
                if not dst.getInput(0):
                    dst.connectInput(0, src)
                    yield ("sleep", SETTLE_MS)
        set_pref("pipeWidth", DEFAULTS["pipeWidth"])
        yield ("sleep", SETTLE_MS)

        gt.section("grab-width-1")
        set_pref("pipeWidth", 1)
        yield ("sleep", SETTLE_MS)
        inp = dangling_input(lone)
        require(inp is not None, "the dangling input is shown at width 1")
        followed = drag_from(beside(inp, 15))
        check(any(near(a, centre(lone)) for a, _ in followed),
              "at width 1 a press 15 px beside the dangling input still drags it (%r)" % followed)
        yield ("sleep", SETTLE_MS)
        inp = dangling_input(lone)
        require(inp is not None, "the dangling input is back at width 1")
        press = beside(inp, 25)
        nearest = nearest_pipe_px(press)
        require(nearest > DANGLING_RADIUS_MIN, "no pipe lies within %g px of the press (nearest %.1f px)"
                % (DANGLING_RADIUS_MIN, nearest))
        pos_before = lone.getPosition()
        followed = drag_from(press)
        check(not followed, "at width 1 a press 25 px beside the dangling input grabs nothing (%r)" % followed)
        check(lone.getPosition() == pos_before, "the press moved no node")
        yield ("sleep", SETTLE_MS)

        gt.section("grab-width-6")
        set_pref("pipeWidth", 6)
        yield ("sleep", SETTLE_MS)
        inp = dangling_input(lone)
        require(inp is not None, "the dangling input is shown at width 6")
        followed = drag_from(beside(inp, 25))
        check(any(near(a, centre(lone)) for a, _ in followed),
              "at width 6 a press 25 px beside the dangling input drags it (%r)" % followed)
        yield ("sleep", SETTLE_MS)

        gt.section("arrow-head-scales")
        extents = {}
        for width in (2, 6):
            set_pref("pipeWidth", width)
            yield ("sleep", SETTLE_MS)
            extents[width] = dangling_extent(lone)
            require(extents[width] is not None, "the dangling input is shown at width %d" % width)
        check(extents[6] - extents[2] >= 2.0,
              "the dangling input's bounds (line pad and arrow head) grow from width 2 to 6 (%g -> %g)"
              % (extents[2], extents[6]))

        gt.section("grab-zoom-half")
        set_pref("pipeWidth", DEFAULTS["pipeWidth"])
        graph = root_graph()
        graph.scale(0.5, 0.5)
        lc = centre(lone)
        graph.centerOn(lc[0] + 150, lc[1])
        yield ("sleep", SETTLE_MS)
        check(abs(root_graph().transform().m11() - 0.5) < 1e-9, "the graph is at zoom 0.5")
        inp = dangling_input(lone)
        require(inp is not None, "the dangling input is shown at zoom 0.5")
        followed = drag_from(beside(inp, 15))
        check(any(near(a, centre(lone)) for a, _ in followed),
              "at zoom 0.5 a press 15 viewport px beside the dangling input drags it (%r)" % followed)
        yield ("sleep", SETTLE_MS)
        root_graph().resetTransform()

        gt.section("output-nub")
        set_pref("pipeWidth", DEFAULTS["pipeWidth"])
        set_pref("outputStyle", OUTPUT_STYLE_NUB)
        feeder = create("Blur", 600, 0)
        taker = create("Blur", 600, 250)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        fc, tc = centre(feeder), centre(taker)
        root_graph().centerOn((fc[0] + lc[0]) / 2.0, (fc[1] + tc[1]) / 2.0)
        yield ("sleep", SETTLE_MS)
        fx, fy = feeder.getPosition()
        fw, fh = feeder.getSize()
        nub = output_stub(feeder)
        require(nub is not None, "the feeder shows an output nub")
        check(abs((nub[0][1] - (fy + fh)) - NUB_RADIUS) <= POSITION_TOLERANCE,
              "the nub reaches %g px below the node (free end at y %g, node bottom %g)"
              % (NUB_RADIUS, nub[0][1], fy + fh))
        shoot("pipe-grab-nub.png")
        set_pref("outputStyle", OUTPUT_STYLE_ARROW)
        yield ("sleep", SETTLE_MS)
        shoot("pipe-grab-arrow.png")
        set_pref("outputStyle", OUTPUT_STYLE_NUB)
        yield ("sleep", SETTLE_MS)
        press = to_view((fc[0], fy + fh + NUB_RADIUS / 2.0))
        drag_between(press, to_view(tc))
        yield ("sleep", SETTLE_MS)
        fed = taker.getInput(0)
        check(fed is not None and fed.getScriptName() == feeder.getScriptName(),
              "a drag from the nub onto another Blur connects it (input %r)" % (fed.getScriptName() if fed else None))

        gt.section("connected-nub")
        check(nub_hovered(feeder) is not None, "the feeder still shows its nub now that it feeds the taker")
        second = create("Blur", 800, 250)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        sc = centre(second)
        root_graph().centerOn((fc[0] + sc[0]) / 2.0, (fc[1] + sc[1]) / 2.0)
        yield ("sleep", SETTLE_MS)
        nub_press = to_view((fc[0], fy + fh + NUB_RADIUS / 2.0))
        send_mouse(QEvent.MouseMove, nub_press, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(nub_hovered(feeder) is True,
              "the connected feeder's nub is highlighted with the pointer on it, over the pipe it feeds")
        shoot("pipe-grab-nub-hover.png")
        drag_between(nub_press, to_view(sc))
        yield ("sleep", SETTLE_MS)
        fed = second.getInput(0)
        check(fed is not None and fed.getScriptName() == feeder.getScriptName(),
              "a drag from the connected feeder's nub onto a third Blur connects it (input %r)"
              % (fed.getScriptName() if fed else None))
        fed = taker.getInput(0)
        check(fed is not None and fed.getScriptName() == feeder.getScriptName(),
              "the feeder still feeds the first taker after the second connection (input %r)"
              % (fed.getScriptName() if fed else None))
        check(nub_hovered(feeder) is not None, "the feeder shows its nub while feeding two Blurs")
        check(nub_hovered(taker) is not None and nub_hovered(second) is not None,
              "the two takers, which feed nothing, show their nubs")

        gt.section("pipes-leave-the-nub")
        fb = bottom_centre(feeder)
        for target in (taker, second):
            check(pipe_item(fb, target, POSITION_TOLERANCE) is not None,
                  "in the Nub style the pipe into %s leaves from the feeder's nub centre %r" % (target.getScriptName(), fb))
        set_pref("outputStyle", OUTPUT_STYLE_ARROW)
        yield ("sleep", SETTLE_MS)
        check(pipe_item(fc, second, POSITION_TOLERANCE) is not None,
              "in the Arrow style the pipe into %s leaves from the feeder's centre %r" % (second.getScriptName(), fc))
        set_pref("outputStyle", OUTPUT_STYLE_NUB)
        yield ("sleep", SETTLE_MS)

        gt.section("defaults-shots")
        for name, value in sorted(DEFAULTS.items()):
            check(settings.getParam(name).getValue() == value, "%s is at its default %g" % (name, value))
        check(settings.getParam("outputStyle").getValue() == OUTPUT_STYLE_NUB, "outputStyle is at its default Nub")
        tw = pipe_bounds_width(feeder, taker, fh)
        check(tw is not None and abs(tw - (ARROW_HEAD_WIDTH_DEFAULT + 2.0)) <= 1.0,
              "the straight-down feeder-to-taker pipe's bounds are its %g px arrow head plus a pixel each side (got %r)"
              % (ARROW_HEAD_WIDTH_DEFAULT, tw))
        away = to_view((fc[0] + 100.0, fy - 150.0))
        require(nearest_pipe_px(away) > DANGLING_RADIUS_DEFAULT, "no pipe lies near the parked pointer")
        send_mouse(QEvent.MouseMove, away, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        shoot("pipe-grab-defaults.png")
        root_graph().scale(2.0, 2.0)
        root_graph().centerOn(fc[0], (fc[1] + tc[1]) / 2.0)
        yield ("sleep", SETTLE_MS)
        shoot("pipe-grab-defaults-zoom2.png")
        root_graph().resetTransform()
        yield ("sleep", SETTLE_MS)

        gt.section("arrowhead-prefs")
        root_graph().centerOn(fc[0], (fc[1] + tc[1]) / 2.0)
        yield ("sleep", SETTLE_MS)
        pw = DEFAULTS["pipeWidth"]
        for head_width, width in ((DEFAULTS["arrowheadWidth"], pw), (8, pw), (8, 2)):
            set_pref("arrowheadWidth", head_width)
            set_pref("pipeWidth", width)
            yield ("sleep", SETTLE_MS)
            tw = pipe_bounds_width(feeder, taker, fh)
            check(tw is not None and abs(tw - (head_width * width + 2.0)) <= 1.0,
                  "Arrowhead Width %g at Pipe Width %d: the straight-down pipe's bounds are a %g px head plus a "
                  "pixel each side (got %r)" % (head_width, width, head_width * width, tw))
        set_pref("arrowheadWidth", DEFAULTS["arrowheadWidth"])
        set_pref("pipeWidth", pw)
        yield ("sleep", SETTLE_MS)
        # A quarter head width off the axis is outside the pipe's own stroke, and inside the head
        # from half way back from the tip to its base.
        across = DEFAULTS["arrowheadWidth"] * pw / 4.0
        default_length = DEFAULTS["arrowheadLength"] * pw
        item = pipe_item(bottom_centre(feeder), taker, POSITION_TOLERANCE)
        require(item is not None, "the feeder-to-taker pipe is shown")
        check(head_contains(item, 0.75 * default_length, across),
              "at the default Arrowhead Length the head holds a point %g px back from its tip" % (0.75 * default_length))
        check(not head_contains(item, 1.2 * default_length, across),
              "at the default Arrowhead Length the head ends %g px back from its tip" % default_length)
        short_length = DEFAULTS["arrowheadLength"] / 2.0
        set_pref("arrowheadLength", short_length)
        yield ("sleep", SETTLE_MS)
        item = pipe_item(bottom_centre(feeder), taker, POSITION_TOLERANCE)
        require(item is not None, "the feeder-to-taker pipe is shown at Arrowhead Length %g" % short_length)
        check(not head_contains(item, 0.75 * default_length, across),
              "at Arrowhead Length %g the head no longer reaches %g px back from its tip"
              % (short_length, 0.75 * default_length))
        check(head_contains(item, 0.75 * short_length * pw, across),
              "at Arrowhead Length %g the head holds a point %g px back from its tip"
              % (short_length, 0.75 * short_length * pw))
        set_pref("arrowheadLength", DEFAULTS["arrowheadLength"])
        # A head wider than twice the grab radius widens the radius to half the head.
        set_pref("arrowheadWidth", 12)
        yield ("sleep", SETTLE_MS)
        pipe = connected_pipe(feeder, taker, fh)
        require(pipe is not None, "the feeder-to-taker pipe is shown at Arrowhead Width 12")
        offset = GRAB_RADIUS_DEFAULT + 3
        press = beside_at(pipe, 0.35, offset)
        report("NOTE wide-head press %g px beside, nearest pipe %.1f px" % (offset, nearest_pipe_px(press)))
        followed = drag_from(press)
        check(any(near(a, centre(taker), fh) for a, _ in followed),
              "with a %g px head a press %g px beside the connected pipe drags it (%r)" % (12 * pw, offset, followed))
        yield ("sleep", SETTLE_MS)
        if not taker.getInput(0):
            taker.connectInput(0, feeder)
        set_pref("arrowheadWidth", DEFAULTS["arrowheadWidth"])
        yield ("sleep", SETTLE_MS)

        gt.section("hover-highlight")
        lc = centre(lone)
        root_graph().centerOn(lc[0] + 150, lc[1])
        yield ("sleep", SETTLE_MS)
        inp = dangling_input(lone)
        require(inp is not None, "the dangling input is shown")
        check(dangling_input_hovered(lone) is False, "the dangling input starts without the hover highlight")
        send_mouse(QEvent.MouseMove, beside(inp, 15), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(dangling_input_hovered(lone) is True, "the dangling input is highlighted with the pointer 15 px beside it")
        shoot("pipe-grab-hover.png")
        away = beside(inp, 120)
        require(nearest_pipe_px(away) > DANGLING_RADIUS_DEFAULT, "no pipe lies near the point away from the input")
        send_mouse(QEvent.MouseMove, away, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(dangling_input_hovered(lone) is False, "the highlight clears with the pointer away from every pipe")

        gt.section("dot-ring")
        set_pref("outputStyle", OUTPUT_STYLE_NUB)
        dot = create("Dot", 1400, 0)
        dc = dot_centre(dot)
        # The Dot is fed from straight above and feeds a Blur straight to its right, so the pipes
        # leave its left side free.
        upper = create("Blur", 0, 0)
        uw, uh = upper.getSize()
        upper.setPosition(dc[0] - uw / 2.0, dc[1] - 150.0 - uh)
        right = create("Blur", 0, 0)
        rw, rh = right.getSize()
        right.setPosition(dc[0] + 200.0, dc[1] - rh / 2.0)
        lower = create("Blur", dc[0] - 250.0, dc[1] + 150.0)
        dot.connectInput(0, upper)
        right.connectInput(0, dot)
        app.clearSelection()
        require(lower.getInput(0) is None, "the Blur under the Dot starts unconnected")
        yield ("sleep", SETTLE_MS)
        root_graph().centerOn(dc[0], dc[1])
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        ring = dot_ring(dot)
        require(ring is not None, "the Dot's output is laid out as a ring around its disk")
        disk_bottom = (dc[0], dc[1] + DOT_DIAMETER / 2.0)
        nubs = [(p1, p2) for p1, p2, _ in pipes() if near(p2, disk_bottom) and near(p1, (disk_bottom[0], disk_bottom[1] + NUB_RADIUS))]
        check(not nubs, "no nub is drawn under the Dot in the Nub style (%r)" % nubs)
        check(pipe_item(dc, right, POSITION_TOLERANCE) is not None,
              "the Dot's pipe into the Blur leaves from the disk's centre %r" % (dc,))
        away = to_view((dc[0] - 100.0, dc[1] + 100.0))
        require(nearest_pipe_px(away) > DANGLING_RADIUS_DEFAULT, "no pipe lies near the parked pointer")
        send_mouse(QEvent.MouseMove, away, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False, "the ring is hidden with the pointer away from the Dot")
        shoot("pipe-grab-dot.png")
        through = pipe_item(dc, right, POSITION_TOLERANCE)
        require(through is not None, "the Dot's pipe into the Blur is shown")
        check(ring.zValue() > through.zValue(),
              "the Dot's ring is drawn above the pipes (z %g over %g)" % (ring.zValue(), through.zValue()))
        stub = output_stub(right)
        require(stub is not None, "the Blur's unconnected output is shown")
        stub_item = line_item(stub[0], stub[1])
        require(stub_item is not None, "the Blur's output nub item is found")
        check(stub_item.zValue() > through.zValue(),
              "a node's output nub is drawn above the pipes (z %g over %g)" % (stub_item.zValue(), through.zValue()))
        into_dot = (dc[0], dc[1] - 70.0)
        out_of_dot = (dc[0] + 80.0, dc[1])
        app.selectNode(dot, False)
        yield ("sleep", SETTLE_MS)
        for where, pt in (("into", into_dot), ("out of", out_of_dot)):
            c = whitest_pixel(pt)
            check(c is not None and not is_white(c),
                  "with the Dot selected its pipe %s it keeps its normal colour (%r)"
                  % (where, c.name() if c is not None else None))
        shoot("pipe-grab-dot-selected.png")
        app.clearSelection()
        app.selectNode(right, False)
        yield ("sleep", SETTLE_MS)
        c = whitest_pixel(out_of_dot)
        check(c is not None and is_white(c),
              "with the Blur the Dot feeds selected, the pipe into it is drawn white (%r)"
              % (c.name() if c is not None else None))
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        send_mouse(QEvent.MouseMove, to_view(dc), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False,
              "the ring stays hidden with the pointer on the Dot's disk, where a press moves the Dot")
        shoot("pipe-grab-dot-ring.png")
        ring_radius = DOT_DIAMETER / 2.0 + DOT_RING_GAP + DEFAULTS["pipeWidth"] / 2.0
        on_ring = to_view((dc[0] - ring_radius - 2.0, dc[1]))
        report("NOTE ring press at %r, nearest pipe %.1f px" % (on_ring, nearest_pipe_px(on_ring)))
        require(nearest_pipe_px(on_ring) > GRAB_RADIUS_DEFAULT, "no pipe is within grab reach of the ring press")
        send_mouse(QEvent.MouseMove, on_ring, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is True, "the ring shows with the pointer on it")
        send_mouse(QEvent.MouseMove, away, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False, "the ring hides again with the pointer away")
        drag_between(on_ring, to_view(centre(lower)))
        yield ("sleep", SETTLE_MS)
        fed = lower.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "a drag from the ring onto a Blur connects the Dot to it (input %r)" % (fed.getScriptName() if fed else None))
        fed = right.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "the Dot still feeds its first Blur (input %r)" % (fed.getScriptName() if fed else None))
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == upper.getScriptName(),
              "the ring drag left the Dot's own input alone (input %r)" % (fed.getScriptName() if fed else None))
        app.clearSelection()
        yield ("sleep", SETTLE_MS)

        gt.section("dot-ring-gap")
        root_graph().centerOn(dc[0], dc[1])
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        up = -math.pi / 2.0
        half_gap = math.pi * DOT_RING_GAP_FRACTION
        # Inside the gap, beside the input pipe within its grab radius but off its arrowhead, and far
        # from the Dot's pipe into the Blur on its right: without the gap the ring would win here.
        in_gap = polar(dc, up + math.radians(30.0), 22.0)
        found = dot_input_pipe(dot)
        require(found is not None, "the Dot's input pipe is shown")
        _, in_dst, in_src = found
        found = None
        report("NOTE gap press %.1f px from the input pipe, %.1f px from the Dot's centre"
               % (dist_to_segment(in_gap, in_dst, in_src), 22.0))
        check(dist_to_segment(in_gap, in_dst, in_src) < GRAB_RADIUS_DEFAULT, "the gap press is within the input pipe's grab radius")
        check(dist_to_segment(in_gap, dc, centre(right)) > GRAB_RADIUS_DEFAULT,
              "the gap press is beyond the grab radius of the Dot's pipe into the Blur")
        send_mouse(QEvent.MouseMove, to_view(in_gap), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False, "the ring is not hit in the gap facing the Dot's input")
        check(dot_input_hovered(dot) is True, "the Dot's input pipe is highlighted with the pointer in the ring's gap")
        opposite = polar(dc, -up, DOT_DIAMETER / 2.0 + DOT_RING_GAP + DEFAULTS["pipeWidth"] / 2.0 + 2.0)
        send_mouse(QEvent.MouseMove, to_view(opposite), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is True, "the ring is hit opposite the Dot's input")
        shoot("pipe-grab-dot-ring-gap.png")
        gap_target = create("Blur", dc[0] + 300.0, dc[1] - 120.0)
        app.clearSelection()
        require(gap_target.getInput(0) is None, "the Blur up and right of the Dot starts unconnected")
        yield ("sleep", SETTLE_MS)
        before = dot.getPosition()
        drag_between(to_view(in_gap), to_view(centre(gap_target)))
        yield ("sleep", SETTLE_MS)
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == gap_target.getScriptName(),
              "a drag from the ring's gap re-routes the Dot's input (input %r)" % (fed.getScriptName() if fed else None))
        check(gap_target.getInput(0) is None, "the drag from the gap pulled no new pipe from the Dot")
        check(dot.getPosition() == before, "the drag from the gap left the Dot in place")
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        found = dot_input_pipe(dot)
        require(found is not None, "the Dot's re-routed input pipe is shown")
        tc = found[2]
        found = None
        towards = math.atan2(tc[1] - dc[1], tc[0] - dc[0])
        send_mouse(QEvent.MouseMove, to_view(polar(dc, up, 22.0)), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is True, "with the input moved away from above the Dot, the ring is hit above it again")
        send_mouse(QEvent.MouseMove, to_view(polar(dc, towards + half_gap / 2.0, 22.0)), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False, "the ring's gap has moved to face the re-routed input")
        dot.disconnectInput(0)
        dot.connectInput(0, upper)
        opposite_target = create("Blur", dc[0] + 300.0, dc[1] + 200.0)
        app.clearSelection()
        require(opposite_target.getInput(0) is None, "the Blur down and right of the Dot starts unconnected")
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        opposite = polar(dc, -up, DOT_DIAMETER / 2.0 + DOT_RING_GAP + DEFAULTS["pipeWidth"] / 2.0 + 2.0)
        drag_between(to_view(opposite), to_view(centre(opposite_target)))
        yield ("sleep", SETTLE_MS)
        fed = opposite_target.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "a drag from the ring opposite the input pulls a new pipe from the Dot (input %r)"
              % (fed.getScriptName() if fed else None))
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == upper.getScriptName(),
              "the drag opposite the input left the Dot's input alone (input %r)" % (fed.getScriptName() if fed else None))
        app.clearSelection()
        yield ("sleep", SETTLE_MS)

        gt.section("dot-ring-zoomed-out")
        far = create("Blur", dc[0] - 250.0, dc[1] - 150.0)
        app.clearSelection()
        require(far.getInput(0) is None, "the Blur up and left of the Dot starts unconnected")
        zoom = 0.25
        root_graph().resetTransform()
        root_graph().scale(zoom, zoom)
        root_graph().centerOn(dc[0], dc[1])
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        dot_pre = dot.getPosition()
        send_mouse(QEvent.MouseMove, to_view(dc), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is False, "zoomed out, the ring stays hidden with the pointer on the Dot's disk")
        # The ring's gap and stroke keep their pixel size at any zoom; the disk scales with the view.
        ring_px = DOT_DIAMETER / 2.0 * zoom + DOT_RING_GAP + DEFAULTS["pipeWidth"] / 2.0
        centre_px = to_view(dc)
        on_ring_far = (centre_px[0] - int(round(ring_px)), centre_px[1])
        report("NOTE zoomed-out ring press at %r, %.1f px left of the centre %r" % (on_ring_far, ring_px, centre_px))
        send_mouse(QEvent.MouseMove, on_ring_far, Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(ring_hovered(dot) is True, "zoomed out, the ring shows with the pointer on it, beside the Dot's own pipes")
        shoot("pipe-grab-dot-ring-zoomed-out.png")
        drag_between(on_ring_far, to_view(centre(far)))
        yield ("sleep", SETTLE_MS)
        fed = far.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "zoomed out, a press on the highlighted ring drags a pipe that connects the Dot to a Blur (input %r)"
              % (fed.getScriptName() if fed else None))
        check(near(dot.getPosition(), dot_pre), "zoomed out, the ring press leaves the Dot where it was (%r -> %r)"
              % (dot_pre, dot.getPosition()))
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == upper.getScriptName(),
              "zoomed out, the ring drag left the Dot's own input alone (input %r)" % (fed.getScriptName() if fed else None))
        root_graph().resetTransform()
        root_graph().centerOn(dc[0], dc[1])
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        before = dot.getPosition()
        disk = to_view(dot_centre(dot))
        drag_between(disk, (disk[0] - 60, disk[1] + 40))
        yield ("sleep", SETTLE_MS)
        after = dot.getPosition()
        check(abs(after[0] - before[0]) > 20.0 or abs(after[1] - before[1]) > 20.0,
              "a drag from the disk moves the Dot (%r -> %r)" % (before, after))
        for taker_node in (right, lower):
            fed = taker_node.getInput(0)
            check(fed is not None and fed.getScriptName() == dot.getScriptName(),
                  "moving the Dot keeps it feeding %s (input %r)"
                  % (taker_node.getScriptName(), fed.getScriptName() if fed else None))

        gt.section("dot-input-arrowhead")
        dc = dot_centre(dot)
        other = create("Blur", dc[0] - 250.0, dc[1] - 250.0)
        yield ("sleep", SETTLE_MS)
        root_graph().centerOn(dc[0], dc[1])
        app.clearSelection()
        app.selectNode(dot, False)
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        found = dot_input_pipe(dot)
        require(found is not None, "the Dot's input pipe is shown")
        item, dst_end, src_end = found
        press_scene = on_head(dst_end, src_end, 2.0)
        d = ((press_scene[0] - dc[0]) ** 2 + (press_scene[1] - dc[1]) ** 2) ** 0.5
        report("NOTE Dot input head press %.1f px from the Dot's centre (indicator %.1f px)" % (d, DOT_INDICATOR_RADIUS))
        check(head_contains(item, 2.0, 0.0), "the press lies on the Dot input's arrowhead")
        check(d > DOT_DIAMETER / 2.0, "the press is off the Dot's disk")
        before = dot.getPosition()
        drag_between(to_view(press_scene), to_view(centre(other)))
        yield ("sleep", SETTLE_MS)
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == other.getScriptName(),
              "a drag from the selected Dot's input arrowhead onto a Blur re-routes the input to it (input %r)"
              % (fed.getScriptName() if fed else None))
        check(dot.getPosition() == before, "the arrowhead drag left the Dot in place")

        app.clearSelection()
        app.selectNode(dot, False)
        yield ("sleep", SETTLE_MS)
        found = dot_input_pipe(dot)
        require(found is not None, "the Dot's re-routed input pipe is shown")
        item, dst_end, src_end = found
        press_scene = on_head(dst_end, src_end, 2.0)
        empty = (dc[0] + 120.0, dc[1] + 120.0)
        drag_between(to_view(press_scene), to_view(empty))
        yield ("sleep", SETTLE_MS)
        check(dot.getInput(0) is None, "a drag from the Dot's input arrowhead over empty graph disconnects it")
        check(dot.getPosition() == before, "the disconnecting drag left the Dot in place")

        app.clearSelection()
        app.selectNode(dot, False)
        yield ("sleep", SETTLE_MS)
        found = dot_input_pipe(dot)
        require(found is not None, "the Dot's unconnected input is shown")
        item, dst_end, src_end = found
        press_scene = on_dangling_dot_head(dst_end, src_end, 2.0)
        d = ((press_scene[0] - dc[0]) ** 2 + (press_scene[1] - dc[1]) ** 2) ** 0.5
        report("NOTE unconnected Dot input head press %.1f px from the Dot's centre" % d)
        check(d > DOT_DIAMETER / 2.0, "the press on the unconnected input's arrowhead is off the Dot's disk")
        drag_between(to_view(press_scene), to_view(centre(upper)))
        yield ("sleep", SETTLE_MS)
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == upper.getScriptName(),
              "a drag from the unconnected Dot input's arrowhead onto a Blur connects it (input %r)"
              % (fed.getScriptName() if fed else None))
        app.clearSelection()

        gt.section("dot-dangling-arrow")
        set_pref("dotOutputHandle", DOT_HANDLE_DANGLING_ARROW)
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        root_graph().centerOn(dc[0], dc[1])
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        check(dot_ring(dot) is None, "with the Dangling Arrow handle the Dot has no ring")
        found = dot_dangling_arrow(dot)
        require(found is not None, "with the Dangling Arrow handle an arrow hangs under the Dot, the Dot feeding nodes or not")
        item, free_end = found
        head_w = item.boundingRect().width()
        found = None
        item = None
        check(head_w >= ARROW_HEAD_WIDTH_DEFAULT,
              "the Dot's dangling arrow has a head %g px across (bounds %g px)" % (ARROW_HEAD_WIDTH_DEFAULT, head_w))
        on_ring_spot = polar(dc, math.pi, DOT_DIAMETER / 2.0 + DOT_RING_GAP + DEFAULTS["pipeWidth"] / 2.0 + 2.0)
        send_mouse(QEvent.MouseMove, to_view(on_ring_spot), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(dot_ring(dot) is None, "a pointer where the ring was shows no ring")
        shoot("pipe-grab-dot-dangling-arrow.png")
        arrow_target = create("Blur", dc[0] + 60.0, dc[1] + 180.0)
        app.clearSelection()
        require(arrow_target.getInput(0) is None, "the Blur under the Dot starts unconnected")
        yield ("sleep", SETTLE_MS)
        dc = dot_centre(dot)
        found = dot_dangling_arrow(dot)
        require(found is not None, "the Dot's dangling arrow is still shown")
        free_end = found[1]
        found = None
        press = (free_end[0], free_end[1] - 5.0)
        before = dot.getPosition()
        drag_between(to_view(press), to_view(centre(arrow_target)))
        yield ("sleep", SETTLE_MS)
        fed = arrow_target.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "a drag from the Dot's dangling arrow onto a Blur connects the Dot to it (input %r)"
              % (fed.getScriptName() if fed else None))
        fed = right.getInput(0)
        check(fed is not None and fed.getScriptName() == dot.getScriptName(),
              "the Dot still feeds its first Blur after the arrow drag (input %r)" % (fed.getScriptName() if fed else None))
        fed = dot.getInput(0)
        check(fed is not None and fed.getScriptName() == upper.getScriptName(),
              "the arrow drag left the Dot's own input alone (input %r)" % (fed.getScriptName() if fed else None))
        check(dot.getPosition() == before, "the arrow drag left the Dot in place")
        app.clearSelection()
        set_pref("dotOutputHandle", DOT_HANDLE_RING)
        yield ("sleep", SETTLE_MS)
        check(dot_ring(dot) is not None, "switching back to the Ring handle gives the Dot its ring again")
        check(dot_dangling_arrow(dot) is None, "switching back to the Ring handle removes the dangling arrow")

        for name, value in sorted(DEFAULTS.items()):
            set_pref(name, value)
        set_pref("outputStyle", OUTPUT_STYLE_NUB)

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
