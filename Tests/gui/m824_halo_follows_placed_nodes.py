"""A selected node's halo follows the node however the node was placed. A Grade, a Blur, a Viewer and
a Group holding two Blurs are moved well away from the origin of their graphs and saved; the project
is reset and loaded again. Each case then selects one node, frames the graph on it and reads the
halo (white, HALO_OFFSET scene units outside the body) back from a grab of the viewport:

  1. a node of the reloaded project (the Grade)
  2. a node pasted at a position, through the graph's own Ctrl+C and Ctrl+V (a guard of the paste
     path: it passes even without the fix)
  3. a node created by script and then moved (the control, which has always worked)
  4. a node inside the reloaded Group, in the Group's own graph
  5. the reloaded Viewer node
  6. a node created by script and left where the graph placed it, never moved

For each, the halo must show beside the body's left edge at HALO_OFFSET, and no
white may show where the node was created, around the origin of its graph. The expected rectangle
is always the node's own getPosition() and getSize(). A NOTE line prints the halo's rectangle
against the body's. Every case is a section and no failed check ends the script. Driven by
Tests/gui/run-gui-test.sh.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m824-halo/out GUI_TEST_TIMEOUT=240 \
        Tests/gui/run-gui-test.sh Tests/gui/m824_halo_follows_placed_nodes.py <AppImage or build/fast/App/Natron>'

The main window must be active and the graph focused, or the keys and the double click are dropped.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
LOAD_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 10.0
WATCHDOG_S = 230
SETTLE_MS = 400
HALO_OFFSET = 5.0
HALO_TOL = 2.0
FRAME_SCALE = 2.0
ORIGIN_SCALE = 1.0
ORIGIN_MARGIN = 30.0
EXCLUDE_MARGIN = 8.0

GRADE_POS = (500.0, 300.0)
BLUR_POS = (900.0, 300.0)
VIEWER_POS = (500.0, 700.0)
GROUP_POS = (1300.0, 300.0)
CHILD_POS = ((450.0, 520.0), (450.0, 820.0))
PASTE_AT = (1100.0, 700.0)
SCRIPTED_POS = (1100.0, 1000.0)

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QCursor, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    PROJECT_PATH = os.path.join(gt.OUT, "m824_halo_follows_placed_nodes.ntpz")

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
        return graphs[0] if graphs else None

    def group_graph(group):
        label = group.getLabel()
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.objectName() == label and w.isVisible()]
        return graphs[0] if graphs else None

    def create(plugin, x, y, group=None):
        node = app.createNode(plugin, -1, group)
        require(node is not None, "create " + plugin, gt.plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def rect_of(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return x, y, w, h

    def frame(graph, scene_x, scene_y, scale):
        graph.resetTransform()
        graph.scale(scale, scale)
        graph.centerOn(scene_x, scene_y)
        graph.viewport().update()
        QApplication.processEvents()

    def frame_on(graph, node, scale=FRAME_SCALE):
        x, y, w, h = rect_of(node)
        frame(graph, x + w / 2.0, y + h / 2.0, scale)

    def send_key(widget, key, modifiers):
        widget.setFocus(Qt.OtherFocusReason)
        QApplication.processEvents()
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, modifiers))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, modifiers))
        QApplication.processEvents()

    def activate_window():
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active",
                "an inactive window drops the graph's keys and clicks")

    def halo_extent(graph, node):
        """The halo as the white pixels in a ring outside the body, as scene units
        (left, top, right, bottom), or None where none shows. The body and a margin inside its
        edge are left out, where node text may be light."""
        image = gt.grab_view(graph)
        s = gt.device_scale(graph, image)
        x, y, w, h = rect_of(node)
        left, top = gt.to_device(graph, image, x, y)
        right, bottom = gt.to_device(graph, image, x + w, y + h)
        reach = 3.0 * HALO_OFFSET * s
        found = []
        for row in range(int(math.floor(top - reach)), int(math.ceil(bottom + reach)) + 1):
            for col in range(int(math.floor(left - reach)), int(math.ceil(right + reach)) + 1):
                if left <= col <= right and top <= row <= bottom:
                    continue
                if gt.is_white(gt.pixel(image, col, row)):
                    found.append((col, row))
        if not found:
            return None
        inv = graph.viewportTransform().inverted()[0]
        ratio = image.devicePixelRatio()
        cols = [c for c, _r in found]
        rows = [r for _c, r in found]
        a = inv.map(QPointF(min(cols) / ratio, min(rows) / ratio))
        b = inv.map(QPointF((max(cols) + 1) / ratio, (max(rows) + 1) / ratio))
        return a.x(), a.y(), b.x(), b.y()

    def halo_beside_left(graph, node):
        image = gt.grab_view(graph)
        s = gt.device_scale(graph, image)
        x, y, _w, h = rect_of(node)
        left, top = gt.to_device(graph, image, x, y)
        row = int(math.floor(top + h * s / 2.0))
        return any(gt.is_white(gt.pixel(image, c, row))
                   for c in range(int(math.floor(left - HALO_OFFSET * s)), int(math.floor(left)) + 1))

    def upper_row_halo(graph, node):
        """The outer edge, in scene x, of the white run beside the body's left edge on a row 20% down
        the body, clear of the side input arrows at mid height. The run is followed outward from the
        body and ends at the first non-white pixel."""
        image = gt.grab_view(graph)
        s = gt.device_scale(graph, image)
        x, y, w, h = rect_of(node)
        left, top = gt.to_device(graph, image, x, y)
        row = int(math.floor(top + h * s * 0.2))
        reach = int(math.ceil(3.0 * HALO_OFFSET * s))
        start = int(math.floor(left))
        outer = None
        for c in range(start, start - reach - 1, -1):
            if gt.is_white(gt.pixel(image, c, row)):
                outer = c
            elif outer is not None:
                break
        return (x - (left - outer) / s) if outer is not None else None

    def siblings(group, node):
        getter = getattr(group, "getChildren", None) if group is not None else app.getChildren
        try:
            nodes = getter() if getter is not None else []
        except Exception:
            nodes = []
        return [n for n in nodes if n.getScriptName() != node.getScriptName()]

    def stray_white(graph, node, group):
        """White pixels in the window around the graph's origin, where a node is created, outside
        the other nodes there; none belongs to a halo of ours."""
        x, y, w, h = rect_of(node)
        frame(graph, 0.0, 0.0, ORIGIN_SCALE)
        image = gt.grab_view(graph)
        left, top = gt.to_device(graph, image, -(w + ORIGIN_MARGIN), -(h + ORIGIN_MARGIN))
        right, bottom = gt.to_device(graph, image, w + ORIGIN_MARGIN, h + ORIGIN_MARGIN)
        keep_out = []
        for other in siblings(group, node):
            ox, oy, ow, oh = rect_of(other)
            a = gt.to_device(graph, image, ox - EXCLUDE_MARGIN, oy - EXCLUDE_MARGIN)
            b = gt.to_device(graph, image, ox + ow + EXCLUDE_MARGIN, oy + oh + EXCLUDE_MARGIN)
            keep_out.append((a[0], a[1], b[0], b[1]))
        count = 0
        for row in range(int(math.floor(top)), int(math.ceil(bottom)) + 1):
            for col in range(int(math.floor(left)), int(math.ceil(right)) + 1):
                if any(k[0] <= col <= k[2] and k[1] <= row <= k[3] for k in keep_out):
                    continue
                if gt.is_white(gt.pixel(image, col, row)):
                    count += 1
        return count

    def origin_overlaps(node):
        """True when the node's rectangle touches the window stray_white() probes around the origin."""
        x, y, w, h = rect_of(node)
        reach_x = w + ORIGIN_MARGIN
        reach_y = h + ORIGIN_MARGIN
        return x <= reach_x and x + w >= -reach_x and y <= reach_y and y + h >= -reach_y

    def fmt(r):
        return "(%.1f, %.1f) to (%.1f, %.1f)" % r if r is not None else "none"

    def case(name, label, graph, node, group, shot_name):
        """Selects node, frames graph on it and checks its halo; a generator."""
        gt.section(name)
        app.clearSelection(group) if group is not None else app.clearSelection()
        app.selectNode(node, True)
        QApplication.processEvents()
        frame_on(graph, node)
        yield ("sleep", SETTLE_MS)
        check(node.isNodeSelected(), "%s: the node is selected" % label)
        x, y, w, h = rect_of(node)
        body = (x, y, x + w, y + h)
        halo = halo_extent(graph, node)
        report("NOTE %s: body %s, halo %s" % (label, fmt(body), fmt(halo)))
        check(halo_beside_left(graph, node), "%s: the halo shows beside the body's left edge" % label)
        lo = upper_row_halo(graph, node)
        check(lo is not None and abs(lo - (x - HALO_OFFSET)) <= HALO_TOL,
              "%s: the halo's left side sits %g units outside the body (at %s, body left %.1f)"
              % (label, HALO_OFFSET, "none" if lo is None else "%.1f" % lo, x))
        gt.shot(shot_name)
        if origin_overlaps(node):
            report("NOTE %s: the node sits within the origin probe area, so the no-halo-at-origin check is skipped" % label)
            return
        stray = stray_white(graph, node, group)
        check(stray == 0, "%s: no halo shows at the graph's origin, where the node was created (%d white pixels)"
              % (label, stray))

    def open_group_graph(group, graph):
        """Opens the Group's own graph as a user does, with a shift double click on the Group node."""
        x, y, w, h = rect_of(group)
        frame_on(graph, group, 1.0)
        pos = QPointF(graph.mapFromScene(QPointF(x + 8.0, y + h / 2.0)))
        vp = graph.viewport()
        for etype, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton),
                               (QEvent.MouseButtonDblClick, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(vp, QMouseEvent(etype, QPointF(pos), vp.mapToGlobal(QPointF(pos)), Qt.LeftButton, buttons, Qt.ShiftModifier))
        QApplication.processEvents()

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the root node graph is up")
        yield from activate_window()
        gt.close_all_panels()

        gt.section("build")
        grade = create("Grade", *GRADE_POS)
        blur = create("Blur", *BLUR_POS)
        viewer = create("Viewer", *VIEWER_POS)
        group = create("Group", *GROUP_POS)
        child_a = create("Blur", CHILD_POS[0][0], CHILD_POS[0][1], group)
        child_b = create("Grade", CHILD_POS[1][0], CHILD_POS[1][1], group)
        names = {"grade": grade.getScriptName(), "blur": blur.getScriptName(), "viewer": viewer.getScriptName(),
                 "group": group.getScriptName(),
                 "child_a": group.getScriptName() + "." + child_a.getScriptName(),
                 "child_b": group.getScriptName() + "." + child_b.getScriptName()}
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        require(app.saveProjectAs(PROJECT_PATH), "save the project to " + PROJECT_PATH)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        require(app.loadProject(PROJECT_PATH) is not None, "reopen " + PROJECT_PATH)
        ok = yield ("until", lambda: all(app.getNode(n) is not None for n in names.values()), LOAD_TIMEOUT_S)
        require(ok, "every saved node is back after reopening")
        yield ("sleep", SETTLE_MS * 2)
        yield from activate_window()
        gt.close_all_panels()
        app.clearSelection()

        r_grade = app.getNode(names["grade"])
        r_blur = app.getNode(names["blur"])
        r_viewer = app.getNode(names["viewer"])
        r_group = app.getNode(names["group"])
        r_child = app.getNode(names["child_a"])
        graph = root_graph()
        require(graph is not None, "the root graph is visible after reopening")
        for label, node, want in (("Grade", r_grade, GRADE_POS), ("Blur", r_blur, BLUR_POS),
                                  ("Viewer", r_viewer, VIEWER_POS), ("Group", r_group, GROUP_POS)):
            got = node.getPosition()
            check(abs(got[0] - want[0]) < 0.01 and abs(got[1] - want[1]) < 0.01,
                  "%s position survives reopening (got %r, want %r)" % (label, got, want))

        yield from case("1 reloaded node", "reloaded Grade", graph, r_grade, None, "m824_halo_reloaded_node.png")

        gt.section("2 pasted node setup")
        app.clearSelection()
        app.selectNode(r_blur, True)
        QApplication.processEvents()
        existing = set(n.getScriptName() for n in app.getChildren())
        frame(graph, PASTE_AT[0], PASTE_AT[1], FRAME_SCALE)
        yield ("sleep", SETTLE_MS)
        send_key(graph, Qt.Key_C, Qt.ControlModifier)
        app.clearSelection()
        QCursor.setPos(graph.viewport().mapToGlobal(graph.mapFromScene(QPointF(*PASTE_AT))))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        send_key(graph, Qt.Key_V, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS * 2)
        pasted = [n for n in app.getChildren() if n.getScriptName() not in existing]
        check(len(pasted) == 1, "Ctrl+C then Ctrl+V in the graph adds one node (got %d)" % len(pasted))
        if pasted:
            report("NOTE pasted node %s at %r, cursor at scene %r" % (pasted[0].getScriptName(), pasted[0].getPosition(), PASTE_AT))
            yield from case("2 pasted node", "pasted Blur", graph, pasted[0], None, "m824_halo_pasted_node.png")

        scripted = app.createNode("Grade", -1, None)
        require(scripted is not None, "create the scripted Grade", gt.plugin_problem("Grade"))
        scripted.setPosition(*SCRIPTED_POS)
        yield ("sleep", SETTLE_MS)
        yield from case("3 scripted then moved", "scripted Grade", graph, scripted, None, "m824_halo_scripted_node.png")

        yield from case("5 viewer", "reloaded Viewer", graph, r_viewer, None, "m824_halo_viewer_node.png")

        placed = app.createNode("Grade", -1, None)
        require(placed is not None, "create the default-placed Grade", gt.plugin_problem("Grade"))
        yield ("sleep", SETTLE_MS)
        report("NOTE default-placed Grade at %r" % (placed.getPosition(),))
        yield from case("6 default placement", "default-placed Grade", graph, placed, None,
                        "m824_halo_default_placed_node.png")

        gt.section("4 group graph setup")
        app.clearSelection()
        open_group_graph(r_group, graph)
        ggraph = None

        def group_up():
            nonlocal ggraph
            ggraph = group_graph(r_group)
            return ggraph is not None
        ok = yield ("until", group_up, POLL_TIMEOUT_S)
        check(ok, "a shift double click on the Group opens its own graph")
        if ok:
            gt.close_all_panels()
            yield ("sleep", SETTLE_MS * 2)
            r_child = app.getNode(names["child_a"])
            yield from case("4 group child", "Group child Blur", ggraph, r_child, r_group, "m824_halo_group_child.png")
            r_child_b = app.getNode(names["child_b"])
            yield from case("4b group second child", "Group child Grade", ggraph, r_child_b, r_group,
                            "m824_halo_group_child_b.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
