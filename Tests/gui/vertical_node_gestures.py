"""Main-graph gestures on vertical nodes, and where a vertical node created from the Tab menu lands.

Covers, with Bezier pipes: an output kiss onto a vertical node connecting the top connector nearest
the dragged output that can take it, an input kiss from a vertical node's dangling input, a shake
disconnecting a vertical node, dropping a node on a curved pipe where the curve, not its chord,
passes, Ctrl+click on a pipe's bend point inserting a Dot, Ctrl-dragging a bend point out into a
Dot, pulling pipes from a vertical node's output connector and from an unconnected input connector,
the output stub hiding once the output is connected, a click on a port picking its pipe up to follow
the cursor until the next click connects it or Escape puts it away, and copy/paste of vertical and mixed graphs
keeping their connections. Then, with a GeoPrimitive selected, creates GeoTransform and GeoNormals
from the Tab menu and checks each lands centred below the one before without overlap, and that a
Blur created under a Constant still lands where classic nodes always have. Last, with Image Node
Style set to Ports: pipes pulled from a Ports Merge's output port (a second one too) and from an
unconnected input row's port, a click carrying a pipe from either, an output kiss onto a Ports Merge taking the free input row nearest
the dragged output, and a Blur created from the Tab menu landing to the right of the selected
Constant, top-aligned. The preferences it changes are restored at the end.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/vertical-gestures/out Tests/gui/run-gui-test.sh \\
        Tests/gui/vertical_node_gestures.py build/fast/App/Natron
Output: gestures-*.png (the nodes each gesture involves).

Drags are synthetic QMouseEvents sent to the NodeGraph's viewport and keys are QKeyEvents sent to
the NodeGraph. The main window must be active before any drag: QGraphicsItem::isActive() is false
in an inactive window, so a press would miss the node. Connectors and pipes are located through the
NodeGraph's connectorAnchor and edgeGeometry test hooks.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 15.0
SETTLE_MS = 400
ZOOM = 1.5
DRAG_STEPS = 6
PIPE_SHAPE_BEZIER = 1
MOVE_TO = 0
# Above a top connector, inside the kiss reach (18 viewport px) of the target's body.
KISS_GAP = 5.0
# How far, in scene units, a carried pipe may end from the cursor.
CARRY_TOLERANCE = 3.0
# A press this far above a vertical body's output connector lands on the body, clear of the dot.
BODY_ABOVE_OUTPUT = 10.0
# Each swing of a shake, in scene units: three times the detector's minimum amplitude.
SWING = 120.0
DOT_DRAG = (40.0, 20.0)
# Past a port's grab area, within the length its unconnected pipe would have.
BESIDE_PORT = 14.0
PLACE_TOLERANCE = 1.5
CLASSIC_GAP = 30.0
STYLE_PORTS = 1
# Clear of every node the script places, below the copied graph.
PASTED_SHOT_DROP = 1500.0

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QKeyEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QMainWindow

    import graph_frame_util as gf
    import guitest as gt
    from guitest import check, report, require

    settings = NatronEngine.natron.getSettings()
    _saved_prefs = {}

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def tab_menu():
        for d in gt.widgets_of("TabTabTabWidget"):
            if d.isVisible():
                return d
        return None

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def set_pref(name, value):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        if name not in _saved_prefs:
            _saved_prefs[name] = p.getValue()
        p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def restore_prefs():
        for pref, value in _saved_prefs.items():
            p = settings.getParam(pref)
            if p is not None:
                p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def style_of(node):
        got = QMetaObject.invokeMethod(root_graph(), "nodeItemState", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return str(got[0]) if got else None

    def name(node):
        return node.getScriptName() if node is not None else None

    def same(a, b):
        return a is not None and b is not None and a.getScriptName() == b.getScriptName()

    def is_dot(node):
        return node is not None and node.getPluginID().split(".")[-1] == "Dot"

    def box(node):
        x, y = node.getPosition()
        w, h = node.getSize()
        return x, y, w, h

    def hook(method, node, number):
        got = QMetaObject.invokeMethod(root_graph(), method, Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()), Q_ARG(int, number))
        require(bool(got), "%s(%s, %d) answers" % (method, node.getScriptName(), number))
        return got

    def anchor(node, input_nb):
        """Scene (x, y) of node's connector input_nb, -1 for its output."""
        got = hook("connectorAnchor", node, input_nb)
        return (got[0], got[1])

    def edge(node, input_nb):
        """(visible, bend point, [(type, (x, y))]) of node's input edge input_nb, -1 for its output."""
        got = hook("edgeGeometry", node, input_nb)
        elements = [(int(got[i]), (got[i + 1], got[i + 2])) for i in range(4, len(got), 3)]
        return bool(got[1]), (got[2], got[3]), elements

    def shown_connector_name(node):
        items = [i for i in root_graph().items() if str(i.data(0)) == "verticalConnectorName" and str(i.data(1)) == name(node)]
        return next((str(i.text()) for i in items if i.isVisible()), "")

    def output_stub_shown(node):
        return edge(node, -1)[0]

    def body_point(node):
        """A point on a vertical node's body, above its output connector."""
        x, y = anchor(node, -1)
        return (x, y - BODY_ABOVE_OUTPUT)

    def classic_centre(node):
        x, y, w, h = box(node)
        return (x + w / 2.0, y + h / 2.0)

    def show(graph, nodes):
        xs = [box(n)[0] for n in nodes] + [box(n)[0] + box(n)[2] for n in nodes]
        ys = [box(n)[1] for n in nodes] + [box(n)[1] + box(n)[3] for n in nodes]
        graph.resetTransform()
        graph.scale(ZOOM, ZOOM)
        graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

    def fresh(graph, nodes):
        app.clearSelection()
        gt.close_all_panels()
        show(graph, nodes)

    def send_mouse(graph, etype, scene_pos, button, buttons, modifiers=Qt.NoModifier, process=True):
        p = graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1]))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(p), button, buttons, modifiers))
        if process:
            QApplication.processEvents()

    def press(graph, pos, modifiers=Qt.NoModifier):
        send_mouse(graph, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        return pos

    def move(graph, start, end, modifiers=Qt.NoModifier, steps=DRAG_STEPS):
        for i in range(1, steps + 1):
            f = i / float(steps)
            pos = (start[0] + (end[0] - start[0]) * f, start[1] + (end[1] - start[1]) * f)
            send_mouse(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton, modifiers)
        return end

    def release(graph, pos, modifiers=Qt.NoModifier):
        send_mouse(graph, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)

    def drag(graph, start, end):
        press(graph, start)
        move(graph, start, end)
        release(graph, end)

    def click(graph, pos):
        press(graph, pos)
        release(graph, pos)

    def hover(graph, start, end):
        """Moves the cursor with no button down, as while a click-carried pipe follows it."""
        for i in range(1, DRAG_STEPS + 1):
            f = i / float(DRAG_STEPS)
            pos = (start[0] + (end[0] - start[0]) * f, start[1] + (end[1] - start[1]) * f)
            send_mouse(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        return end

    def check_carried(node, input_nb, cursor, message):
        """The pipe of node's connector input_nb (-1 for its output) is drawn from it to the cursor."""
        visible, _bend, elements = edge(node, input_nb)
        port = anchor(node, input_nb)
        ends = (elements[0][1], elements[-1][1]) if elements else (port, port)
        free, held = ends if input_nb >= 0 else (ends[1], ends[0])
        off = math.hypot(free[0] - cursor[0], free[1] - cursor[1])
        check(visible and off <= CARRY_TOLERANCE, "%s (visible %s, port %r, held end %r, free end %r, cursor %r)"
              % (message, visible, port, held, free, cursor))

    def key(graph, etype, k, modifiers):
        QApplication.sendEvent(graph, QKeyEvent(etype, k, modifiers))
        QApplication.processEvents()

    def kiss_at(graph, pos):
        """Presses and lets go of Ctrl during a drag held at pos, which makes the previewed kiss."""
        key(graph, QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier)
        send_mouse(graph, QEvent.MouseMove, (pos[0] + 0.5, pos[1]), Qt.NoButton, Qt.LeftButton, Qt.ControlModifier)
        send_mouse(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.LeftButton, Qt.ControlModifier)
        key(graph, QEvent.KeyRelease, Qt.Key_Control, Qt.NoModifier)

    def press_ctrl(graph):
        """Ctrl goes down as X11 delivers it: the event carries the modifier state from before the
        press, so the graph sees Ctrl held and shows the bend points."""
        graph.setFocus()
        key(graph, QEvent.KeyPress, Qt.Key_Control, Qt.NoModifier)

    def release_ctrl(graph):
        key(graph, QEvent.KeyRelease, Qt.Key_Control, Qt.ControlModifier)

    def escape(graph):
        key(graph, QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier)
        key(graph, QEvent.KeyRelease, Qt.Key_Escape, Qt.NoModifier)

    def shake(graph, pos, swings=5):
        """Fast horizontal swings of SWING about pos, sent back to back."""
        x, y = pos
        for i in range(swings):
            to = x + SWING if i % 2 == 0 else x
            frm = x if i % 2 == 0 else x + SWING
            send_mouse(graph, QEvent.MouseMove, ((frm + to) / 2.0, y), Qt.NoButton, Qt.LeftButton, Qt.NoModifier, False)
            send_mouse(graph, QEvent.MouseMove, (to, y), Qt.NoButton, Qt.LeftButton, Qt.NoModifier, False)
        QApplication.processEvents()
        return (x + SWING if swings % 2 == 1 else x, y)

    def shot(graph, label, nodes):
        """Saves nodes, reframed for the shot only: the gestures keep their own view."""
        with gf.framed(graph, nodes, ZOOM):
            gf.save_nodes(graph, nodes, "gestures-%s.png" % label)

    def cubic_at(points, t):
        (p0, p1, p2, p3) = points
        u = 1.0 - t
        a, b, c, d = u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t
        return (a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0], a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1])

    def distance_to_line(p, a, b):
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy)
        return abs((p[0] - a[0]) * dy - (p[1] - a[1]) * dx) / n if n > 0 else math.hypot(p[0] - a[0], p[1] - a[1])

    def new_nodes(before):
        return [n for n in app.getChildren() if n.getScriptName() not in before]

    def by_plugin(nodes, plugin_id):
        found = [n for n in nodes if n.getPluginID() == plugin_id]
        return found[0] if len(found) == 1 else None

    def activate(graph):
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active",
                "QGraphicsItem::isActive() is false in an inactive window, so a press misses the node")
        graph.setFocus()
        QApplication.processEvents()

    def tab_create(graph, selected, plugin_id):
        """Creates plugin_id from the Tab menu with only selected selected, as a user would."""
        before = set(n.getScriptName() for n in app.getChildren())
        app.clearSelection()
        app.selectNode(selected, False)
        QApplication.processEvents()
        yield from activate(graph)
        QTest.keyClick(graph, Qt.Key_Tab)
        ok = yield ("until", lambda: tab_menu() is not None, POLL_TIMEOUT_S)
        require(ok, "the Tab menu opens")
        popup = tab_menu()
        line_edit = popup.findChildren(QLineEdit)[0]
        view = popup.findChildren(QListView)[0]
        line_edit.setText(plugin_id)
        QApplication.processEvents()
        model = view.model()
        entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
        row = next((r for r, e in enumerate(entries) if e.split("[")[0].strip() == plugin_id), -1)
        if row < 0:
            QTest.keyClick(popup, Qt.Key_Escape)
        require(row >= 0, "the Tab menu lists %s" % plugin_id, "entries: %r" % entries)
        view.setCurrentIndex(model.index(row, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)
        popup = line_edit = view = model = None
        ok = yield ("until", lambda: tab_menu() is None, 5.0)
        check(ok, "the Tab menu closes after choosing " + plugin_id)
        yield ("sleep", SETTLE_MS)
        gt.close_all_panels()
        created = new_nodes(before)
        require(len(created) == 1 and created[0].getPluginID() == plugin_id,
                "the Tab menu created one %s (got %r)" % (plugin_id, [n.getPluginID() for n in created]))
        return created[0]

    def check_pasted(label, originals, links):
        """Copies originals, pastes them and checks each link (dest index, input, source index)
        holds between the pasted copies, drawn from the pasted items."""
        app.setSelection(originals)
        QApplication.processEvents()
        before = set(n.getScriptName() for n in app.getChildren())
        app.copySelectedNodes()
        app.pasteNodes()
        QApplication.processEvents()
        pasted = new_nodes(before)
        require(len(pasted) == len(originals), "%s: pasting made %d nodes (got %d)" % (label, len(originals), len(pasted)))
        copies = [by_plugin(pasted, n.getPluginID()) for n in originals]
        require(all(c is not None for c in copies), "%s: one pasted copy per original" % label)
        for dest, input_nb, source in links:
            got = copies[dest].getInput(input_nb)
            check(same(got, copies[source]), "%s: pasted %s input %d is fed by pasted %s (got %s)"
                  % (label, name(copies[dest]), input_nb, name(copies[source]), name(got)))
            state = hook("inputEdgeState", copies[dest], input_nb)
            check(state[0] == name(copies[source]) and bool(state[1]) and bool(state[2]),
                  "%s: the pasted pipe into %s input %d is drawn from the pasted item (state %r)"
                  % (label, name(copies[dest]), input_nb, list(state)))
        return copies

    def steps():
        try:
            yield from checks()
        finally:
            restore_prefs()

    def checks():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        graph = root_graph()
        gt.close_all_panels()
        set_pref("pipeShape", PIPE_SHAPE_BEZIER)
        yield from activate(graph)

        # ---- an output kiss lands on the top connector nearest the dragged output that takes it.
        gt.section("output-kiss")
        displace = create("GeoDisplace", 0, 300)
        prim = create("GeoPrimitive", 400, 0)
        image = create("Constant", 700, 0)
        fresh(graph, [displace, prim, image])
        yield ("sleep", SETTLE_MS)
        source_at = anchor(displace, 0)
        image_at = anchor(displace, 1)
        report("NOTE GeoDisplace connectors: source %r, image %r" % (source_at, image_at))
        start = press(graph, body_point(prim))
        out = anchor(prim, -1)
        end = (start[0] + source_at[0] - out[0], start[1] + source_at[1] - KISS_GAP - out[1])
        move(graph, start, end)
        kiss_at(graph, end)
        yield ("sleep", SETTLE_MS)
        shot(graph, "01-output-kiss-geometry", [displace, prim])
        release(graph, end)
        yield ("sleep", SETTLE_MS)
        check(same(displace.getInput(0), prim), "output-kiss: GeoPrimitive feeds the Source connector it was kissed onto "
              "(input 0 %s, input 1 %s)" % (name(displace.getInput(0)), name(displace.getInput(1))))
        cx, cy, cw, ch = box(image)
        start = press(graph, classic_centre(image))
        end = (start[0] + image_at[0] - (cx + cw / 2.0), start[1] + image_at[1] - KISS_GAP - (cy + ch))
        move(graph, start, end)
        kiss_at(graph, end)
        yield ("sleep", SETTLE_MS)
        release(graph, end)
        yield ("sleep", SETTLE_MS)
        check(same(displace.getInput(1), image), "output-kiss: the Constant feeds the Image connector it was kissed onto "
              "(input 1 %s)" % name(displace.getInput(1)))
        check(same(displace.getInput(0), prim), "output-kiss: the Source connector keeps GeoPrimitive")
        # Both were kissed onto neighbouring connectors, so they cover each other.
        prim.setPosition(-120, 150)
        image.setPosition(110, 150)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)
        shot(graph, "02-output-kiss-image", [displace, prim, image])

        # ---- an input kiss: a vertical node's free input port dropped on a vertical body.
        gt.section("input-kiss")
        upstream = create("GeoPrimitive", 1200, 0)
        mover = create("GeoTransform", 1500, 300)
        fresh(graph, [upstream, mover])
        yield ("sleep", SETTLE_MS)
        check(not edge(mover, 0)[0], "input-kiss: GeoTransform's unconnected input draws no pipe")
        tip = anchor(mover, 0)
        target = body_point(upstream)
        start = press(graph, body_point(mover))
        end = (start[0] + target[0] - tip[0], start[1] + target[1] - tip[1])
        move(graph, start, end)
        kiss_at(graph, end)
        yield ("sleep", SETTLE_MS)
        release(graph, end)
        yield ("sleep", SETTLE_MS)
        shot(graph, "03-input-kiss", [upstream, mover])
        check(same(mover.getInput(0), upstream), "input-kiss: GeoTransform's input takes the GeoPrimitive it was kissed onto "
              "(got %s)" % name(mover.getInput(0)))

        # ---- a shake disconnects a vertical node as it does a classic one.
        gt.section("shake")
        top = create("GeoPrimitive", 2400, 0)
        middle = create("GeoTransform", 2400, 200)
        bottom = create("GeoNormals", 2400, 400)
        check(middle.connectInput(0, top) and bottom.connectInput(0, middle), "shake: connect the chain")
        fresh(graph, [top, middle, bottom])
        yield ("sleep", SETTLE_MS)
        start = press(graph, body_point(middle))
        pos = move(graph, start, (start[0] + 200.0, start[1]))
        check(same(middle.getInput(0), top) and same(bottom.getInput(0), middle), "shake: a plain drag keeps the pipes")
        pos = shake(graph, pos)
        yield ("sleep", SETTLE_MS)
        release(graph, pos)
        yield ("sleep", SETTLE_MS)
        shot(graph, "04-shake", [top, middle, bottom])
        check(middle.getInput(0) is None, "shake: the shaken vertical node's input is disconnected")
        check(bottom.getInput(0) is None, "shake: the vertical node it fed is disconnected")

        # ---- dropping a node where the curved pipe runs, away from its chord, inserts it.
        gt.section("drop-insert")
        src = create("GeoPrimitive", 3400, 0)
        dst = create("GeoTransform", 4200, 400)
        mover = create("GeoNormals", 3400, 700)
        check(dst.connectInput(0, src), "drop-insert: connect GeoPrimitive to GeoTransform")
        fresh(graph, [src, dst, mover])
        yield ("sleep", SETTLE_MS)
        _visible, _bend, elements = edge(dst, 0)
        require(len(elements) == 4, "drop-insert: the pipe is one cubic curve (%d elements)" % len(elements))
        curve = tuple(p for _t, p in elements)
        on_curve = max((cubic_at(curve, t / 20.0) for t in range(1, 20)),
                       key=lambda p: distance_to_line(p, curve[0], curve[3]))
        report("NOTE drop-insert: curve point %r lies %.1f from the chord"
               % (on_curve, distance_to_line(on_curve, curve[0], curve[3])))
        grip = body_point(mover)
        mx, my = anchor(mover, -1)
        body_centre = (mx, my - box(mover)[3] / 2.0)
        end = (grip[0] + on_curve[0] - body_centre[0], grip[1] + on_curve[1] - body_centre[1])
        press(graph, grip)
        move(graph, grip, end)
        yield ("sleep", SETTLE_MS)
        shot(graph, "05-drop-insert-hint", [src, dst, mover])
        release(graph, end)
        yield ("sleep", SETTLE_MS)
        shot(graph, "06-drop-insert", [src, dst, mover])
        check(same(dst.getInput(0), mover) and same(mover.getInput(0), src),
              "drop-insert: the dropped node is spliced into the curved pipe (GeoTransform <- %s, GeoNormals <- %s)"
              % (name(dst.getInput(0)), name(mover.getInput(0))))

        # ---- Ctrl+click on a curved pipe's bend point inserts a Dot there.
        gt.section("dot-insert")
        src = create("GeoPrimitive", 5000, 0)
        dst = create("GeoTransform", 5400, 400)
        check(dst.connectInput(0, src), "dot-insert: connect GeoPrimitive to GeoTransform")
        fresh(graph, [src, dst])
        yield ("sleep", SETTLE_MS)
        bend = edge(dst, 0)[1]
        press_ctrl(graph)
        send_mouse(graph, QEvent.MouseButtonPress, bend, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        yield ("sleep", SETTLE_MS)
        send_mouse(graph, QEvent.MouseButtonRelease, bend, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)
        release_ctrl(graph)
        escape(graph)
        yield ("sleep", SETTLE_MS)
        shot(graph, "07-dot-insert", [src, dst])
        dot = dst.getInput(0)
        check(is_dot(dot) and same(dot.getInput(0), src),
              "dot-insert: GeoTransform is fed by a Dot the GeoPrimitive feeds (input %s)" % name(dot))

        # ---- Ctrl-dragging a bend point pulls a new bend out of the curve.
        gt.section("bend-point")
        src = create("GeoPrimitive", 6000, 0)
        dst = create("GeoTransform", 6400, 400)
        check(dst.connectInput(0, src), "bend-point: connect GeoPrimitive to GeoTransform")
        fresh(graph, [src, dst])
        yield ("sleep", SETTLE_MS)
        bend = edge(dst, 0)[1]
        end = (bend[0] + DOT_DRAG[0], bend[1] + DOT_DRAG[1])
        press_ctrl(graph)
        send_mouse(graph, QEvent.MouseButtonPress, bend, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        move(graph, bend, end, Qt.ControlModifier)
        send_mouse(graph, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)
        release_ctrl(graph)
        yield ("sleep", SETTLE_MS)
        shot(graph, "08-bend-point", [src, dst])
        dot = dst.getInput(0)
        if check(is_dot(dot) and same(dot.getInput(0), src), "bend-point: the pipe runs through a new Dot (input %s)" % name(dot)):
            dx, dy = dot.getPosition()
            check(abs(dx - bend[0]) > 1.0 or abs(dy - bend[1]) > 1.0,
                  "bend-point: the drag moved the new Dot off the bend point (Dot at %r, bend %r)" % ((dx, dy), bend))

        # ---- pipes pulled from connectors, which draw no stub while unconnected.
        gt.section("connector-drag")
        src = create("GeoPrimitive", 7000, 0)
        first = create("GeoTransform", 6800, 300)
        second = create("GeoNormals", 7200, 300)
        third = create("GeoTransform", 7600, 300)
        fresh(graph, [src, first, second, third])
        yield ("sleep", SETTLE_MS)
        check(not output_stub_shown(src), "connector-drag: an unconnected vertical output draws no stub")
        for what, node, input_nb, side in (("input", first, 0, -1.0), ("output", src, -1, 1.0)):
            at = anchor(node, input_nb)
            press(graph, at)
            move(graph, at, (at[0] + 60.0, at[1] + side * 60.0))
            check(edge(node, input_nb)[0], "connector-drag: dragging from a free %s port draws the pipe" % what)
            release(graph, (at[0] + 60.0, at[1] + side * 60.0))
            yield ("sleep", SETTLE_MS)
            check(not edge(node, input_nb)[0], "connector-drag: a %s pipe dropped on empty space leaves only the port" % what)
            beside = (at[0], at[1] + side * BESIDE_PORT)
            press(graph, beside)
            move(graph, beside, (at[0], at[1] + side * 60.0))
            check(not edge(node, input_nb)[0], "connector-drag: a press beside a free %s port starts no pipe" % what)
            release(graph, (at[0], at[1] + side * 60.0))
            app.clearSelection()
            click(graph, at)
            cursor = hover(graph, at, (at[0] + 60.0, at[1] + side * 60.0))
            yield ("sleep", SETTLE_MS)
            shot(graph, "09-carried-%s" % what, [src, first])
            check_carried(node, input_nb, cursor, "connector-click: a click on a free %s port picks its pipe up" % what)
            x, y = node.getPosition()
            node.setPosition(x + 10.0, y)
            yield ("sleep", SETTLE_MS)
            check_carried(node, input_nb, cursor, "connector-click: the %s pipe stays at the cursor as its node moves" % what)
            node.setPosition(x, y)
            escape(graph)
            yield ("sleep", SETTLE_MS)
            check(not edge(node, input_nb)[0], "connector-click: Escape leaves only the %s port" % what)
            click(graph, at)
            empty = hover(graph, at, (at[0] + 60.0, at[1] + side * 60.0))
            click(graph, empty)
            yield ("sleep", SETTLE_MS)
            check(not edge(node, input_nb)[0], "connector-click: a click on empty space leaves only the %s port" % what)
        check(first.getInput(0) is None, "connector-drag: none of these gestures connects anything")
        for what, start, end in (("input", anchor(first, 0), anchor(src, -1)), ("output", anchor(src, -1), anchor(first, 0))):
            click(graph, start)
            hover(graph, start, end)
            click(graph, end)
            yield ("sleep", SETTLE_MS)
            check(same(first.getInput(0), src), "connector-click: a pipe carried from the %s port connects to the port clicked "
                  "(GeoTransform <- %s)" % (what, name(first.getInput(0))))
            check(not output_stub_shown(src), "connector-click: connecting from the %s port leaves no stub" % what)
            first.disconnectInput(0)
            yield ("sleep", SETTLE_MS)
            check(not edge(first, 0)[0] and not output_stub_shown(src),
                  "connector-click: disconnected again, both ports from the %s click draw no pipe" % what)
        start = anchor(src, -1)
        click(graph, start)
        cursor = hover(graph, start, (start[0] + 60.0, start[1] + 60.0))
        check(second.connectInput(0, src), "connector-click: connect the carried output elsewhere")
        yield ("sleep", SETTLE_MS)
        check_carried(src, -1, cursor, "connector-click: the output pipe stays carried when its node gains an output")
        escape(graph)
        second.disconnectInput(0)
        yield ("sleep", SETTLE_MS)
        check(not output_stub_shown(src), "connector-click: Escape puts the output pipe away")
        press(graph, anchor(src, -1))
        move(graph, anchor(src, -1), anchor(first, 0))
        got = shown_connector_name(first)
        check(got == "Source", "connector-drag: a pipe held over GeoTransform's input port names it (got %r)" % got)
        away = (anchor(src, -1)[0] + 60.0, anchor(src, -1)[1] + 60.0)
        move(graph, anchor(first, 0), away)
        release(graph, away)
        yield ("sleep", SETTLE_MS)
        check(first.getInput(0) is None, "connector-drag: the held pipe let go on empty space connects nothing")
        drag(graph, anchor(src, -1), anchor(first, 0))
        yield ("sleep", SETTLE_MS)
        check(same(first.getInput(0), src), "connector-drag: output connector onto an input connector connects "
              "(GeoTransform <- %s)" % name(first.getInput(0)))
        check(not output_stub_shown(src), "connector-drag: the connected output hides its stub")
        drag(graph, anchor(src, -1), anchor(second, 0))
        yield ("sleep", SETTLE_MS)
        shot(graph, "09-second-pipe", [src, first, second])
        check(same(second.getInput(0), src) and same(first.getInput(0), src),
              "connector-drag: a connected output connector pulls a second pipe (GeoNormals <- %s, GeoTransform <- %s)"
              % (name(second.getInput(0)), name(first.getInput(0))))
        check(not output_stub_shown(src), "connector-drag: the stub stays hidden after the second pipe")
        drag(graph, anchor(third, 0), anchor(src, -1))
        yield ("sleep", SETTLE_MS)
        shot(graph, "10-input-connector-drag", [src, first, second, third])
        check(same(third.getInput(0), src), "connector-drag: an input connector dragged onto an output connector connects "
              "(got %s)" % name(third.getInput(0)))
        start = anchor(src, -1)
        click(graph, start)
        cursor = hover(graph, start, (start[0] + 60.0, start[1] + 60.0))
        yield ("sleep", SETTLE_MS)
        check_carried(src, -1, cursor, "connector-click: a click on a connected output connector picks up a new pipe")
        escape(graph)
        yield ("sleep", SETTLE_MS)
        check(not output_stub_shown(src), "connector-click: Escape hides the connected output's pipe again")
        check(same(first.getInput(0), src) and same(second.getInput(0), src) and same(third.getInput(0), src),
              "connector-drag: the click changes no connection")

        # ---- copy/paste keeps connections in vertical and mixed graphs.
        gt.section("copy-paste")
        a = create("GeoPrimitive", 8200, 0)
        b = create("GeoTransform", 8200, 200)
        c = create("GeoNormals", 8200, 400)
        check(b.connectInput(0, a) and c.connectInput(0, b), "copy-paste: connect the vertical chain")
        check_pasted("copy-paste vertical", [a, b, c], [(1, 0, 0), (2, 0, 1)])
        constant = create("Constant", 9000, 0)
        geo = create("GeoPrimitive", 9300, 0)
        displace = create("GeoDisplace", 9150, 300)
        check(displace.connectInput(0, geo) and displace.connectInput(1, constant), "copy-paste: connect the mixed graph")
        originals = [constant, geo, displace]
        copies = check_pasted("copy-paste mixed", originals, [(2, 0, 1), (2, 1, 0)])
        # Pasted nodes land on the nodes pasted before them.
        for original, copy in zip(originals, copies):
            x, y = original.getPosition()
            copy.setPosition(x, y + PASTED_SHOT_DROP)
        yield ("sleep", SETTLE_MS)
        shot(graph, "11-pasted-mixed", copies)

        # ---- a vertical node created from the Tab menu lands under its input; classic nodes as before.
        gt.section("placement")
        stub = settings.getParam("outputStubLength").getValue()
        root = create("GeoPrimitive", 10000, 0)
        fresh(graph, [root])
        yield ("sleep", SETTLE_MS)
        chain = [root]
        for plugin_id in ("GeoTransform", "GeoNormals"):
            made = yield from tab_create(graph, chain[-1], plugin_id)
            check(same(made.getInput(0), chain[-1]), "placement: %s is connected to %s" % (plugin_id, name(chain[-1])))
            chain.append(made)
        show(graph, chain)
        yield ("sleep", SETTLE_MS)
        shot(graph, "12-placement-vertical", chain)
        for upper, lower in zip(chain, chain[1:]):
            ux, uy, uw, uh = box(upper)
            lx, ly, lw, lh = box(lower)
            report("NOTE placement: %s at %r, %s at %r" % (name(upper), box(upper), name(lower), box(lower)))
            upper_out = anchor(upper, -1)
            lower_out = anchor(lower, -1)
            lower_in = anchor(lower, 0)
            check(abs(upper_out[0] - lower_out[0]) <= PLACE_TOLERANCE,
                  "placement: %s's body is centred under %s's (output connectors at x %.1f and %.1f)"
                  % (name(lower), name(upper), lower_out[0], upper_out[0]))
            check(lower_in[1] - upper_out[1] >= stub - PLACE_TOLERANCE,
                  "placement: %s's top sits at least one output stub (%d) below %s's body (gap %.1f)"
                  % (name(lower), stub, name(upper), lower_in[1] - upper_out[1]))
            check(ly >= uy + uh - PLACE_TOLERANCE,
                  "placement: %s does not overlap %s" % (name(lower), name(upper)))
        constant = create("Constant", 11000, 0)
        fresh(graph, [constant])
        yield ("sleep", SETTLE_MS)
        blur = yield from tab_create(graph, constant, "Blur")
        cx, cy, cw, ch = box(constant)
        bx, by, bw, bh = box(blur)
        report("NOTE placement: Constant at %r, Blur at %r" % (box(constant), box(blur)))
        check(abs((cx + cw / 2.0) - (bx + bw / 2.0)) <= PLACE_TOLERANCE, "placement: a classic Blur is centred under the Constant")
        check(abs(by - (cy + ch + CLASSIC_GAP)) <= PLACE_TOLERANCE,
              "placement: a classic Blur lands %d below the Constant (gap %.1f)" % (CLASSIC_GAP, by - (cy + ch)))

        # ---- Ports style: pipes from port rows, kiss onto a port node, placement to the right.
        gt.section("ports")
        set_pref("imageNodeStyle", STYLE_PORTS)
        source = create("Constant", 12000, 0)
        merge = create("Merge", 12400, 0)
        grade = create("Grade", 12800, 0)
        grade2 = create("Grade", 12800, 300)
        made = [source, merge, grade, grade2]
        ok = yield ("until", lambda: all(style_of(n) == "ports" for n in made), POLL_TIMEOUT_S)
        require(ok, "ports: Constant, Merge and Grade are drawn with ports (got %r)" % [style_of(n) for n in made])
        fresh(graph, made)
        yield ("sleep", SETTLE_MS)
        check(not output_stub_shown(merge), "ports: an unconnected Ports output draws no stub")
        drag(graph, anchor(merge, -1), anchor(grade, 0))
        yield ("sleep", SETTLE_MS)
        check(same(grade.getInput(0), merge), "ports: Merge's output port dragged onto Grade's input row connects "
              "(Grade <- %s)" % name(grade.getInput(0)))
        drag(graph, anchor(merge, -1), anchor(grade2, 0))
        yield ("sleep", SETTLE_MS)
        shot(graph, "13-ports-output-drag", [source, merge, grade, grade2])
        check(same(grade2.getInput(0), merge) and same(grade.getInput(0), merge),
              "ports: a connected output port pulls a second pipe (second Grade <- %s, Grade <- %s)"
              % (name(grade2.getInput(0)), name(grade.getInput(0))))
        check(not output_stub_shown(merge), "ports: the output draws no stub after the drags")
        start = anchor(merge, 0)
        click(graph, start)
        cursor = hover(graph, start, (start[0] - 60.0, start[1] + 60.0))
        yield ("sleep", SETTLE_MS)
        check_carried(merge, 0, cursor, "ports: a click on an unconnected input port picks its pipe up")
        escape(graph)
        yield ("sleep", SETTLE_MS)
        check(merge.getInput(0) is None and not edge(merge, 0)[0], "ports: Escape connects nothing and hides the pipe again")
        start = anchor(source, -1)
        click(graph, start)
        click(graph, hover(graph, start, anchor(merge, 1)))
        yield ("sleep", SETTLE_MS)
        check(same(merge.getInput(1), source) and not output_stub_shown(source),
              "ports: a pipe carried from the Constant's output connects to the A row clicked (A <- %s)" % name(merge.getInput(1)))
        merge.disconnectInput(1)
        yield ("sleep", SETTLE_MS)
        drag(graph, anchor(merge, 1), anchor(source, -1))
        yield ("sleep", SETTLE_MS)
        shot(graph, "14-ports-input-drag", [source, merge, grade, grade2])
        check(same(merge.getInput(1), source), "ports: Merge's unconnected A port dragged onto the Constant's output connects "
              "(A <- %s)" % name(merge.getInput(1)))
        check(merge.getInput(0) is None, "ports: Merge's B input stays free")

        feeder = create("Constant", 12000, 700)
        target = create("Merge", 12400, 700)
        ok = yield ("until", lambda: style_of(feeder) == "ports" and style_of(target) == "ports", POLL_TIMEOUT_S)
        require(ok, "ports: the kiss nodes are drawn with ports")
        fresh(graph, [feeder, target])
        yield ("sleep", SETTLE_MS)
        a_port = anchor(target, 1)
        out = anchor(feeder, -1)
        start = press(graph, classic_centre(feeder))
        end = (start[0] + a_port[0] - KISS_GAP - out[0], start[1] + a_port[1] - out[1])
        move(graph, start, end)
        kiss_at(graph, end)
        yield ("sleep", SETTLE_MS)
        shot(graph, "15-ports-kiss", [feeder, target])
        release(graph, end)
        yield ("sleep", SETTLE_MS)
        check(same(target.getInput(1), feeder) and target.getInput(0) is None,
              "ports: a kiss onto a Ports Merge takes the A row nearest the dragged output (B %s, A %s)"
              % (name(target.getInput(0)), name(target.getInput(1))))

        anchor_node = create("Constant", 13600, 0)
        fresh(graph, [anchor_node])
        yield ("sleep", SETTLE_MS)
        blur = yield from tab_create(graph, anchor_node, "Blur")
        ok = yield ("until", lambda: style_of(blur) == "ports", POLL_TIMEOUT_S)
        check(ok, "ports: the Blur made from the Tab menu is drawn with ports")
        show(graph, [anchor_node, blur])
        yield ("sleep", SETTLE_MS)
        shot(graph, "16-ports-placement", [anchor_node, blur])
        ax, ay, aw, ah = box(anchor_node)
        bx, by, bw, bh = box(blur)
        report("NOTE ports placement: Constant at %r, Blur at %r" % (box(anchor_node), box(blur)))
        check(same(blur.getInput(0), anchor_node), "ports placement: the Blur is connected to the Constant")
        check(bx >= ax + aw - PLACE_TOLERANCE, "ports placement: the Blur lands right of the Constant (Blur x %.1f, Constant right %.1f)"
              % (bx, ax + aw))
        check(abs(by - ay) <= PLACE_TOLERANCE, "ports placement: the Blur is top-aligned with the Constant (y %.1f and %.1f)" % (by, ay))

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
