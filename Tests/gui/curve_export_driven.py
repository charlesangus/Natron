"""A parameter driven by a Curve Network's Export, used at 1920x1080.

Builds CurveNetwork -> Noise -> Export targeting Transform1.translate.x, with keys on
translate.x underneath. While the export drives it, the x field is read-only and in the driven
colour (property animation 4), the viewer's transform handle sits at the driven value at two
frames, a drag on the handle is refused with a status message and leaves the keys alone, the
curve editor plots the driven values, the Dope Sheet refuses to select or delete the keys, and the
field's menu has Go To Curve Network, which enters the network. The Node Graph draws one link
line from CurveNetwork1 to Transform1 while the export drives it, found among the graph scene's
items by its tool tip ("... (driven)"), and none while Active is off or the network is deleted.
Turning Active off gives the keys' values back bit for bit; deleting the network posts one status
message and undoing the deletion drives the field again.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_export_driven.py <Natron binary>

Shots, one per state: curve_export_driven_panel.png (the Transform panel, x driven),
curve_export_driven_curve_editor.png, curve_export_driven_dope_sheet.png and
curve_export_driven_menu.png (the x field's menu with Go To Curve Network),
curve_export_driven_graph.png (the main Node Graph with the line from the network to the Transform).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 400
SETTLE_MS = 500
RENDER_MS = 1500
FPS = 24.0
FIRST, LAST = 1, 25
# The driven plot is steep (tens of pixels per frame), so a small error in the predicted x
# column moves the expected y a long way; the horizontal search covers it.
HORIZONTAL_SLACK_PX = 3
CURVE = "translate_x"
AMPLITUDE = 600.0
KEYS = ((FIRST, 10.0), (LAST, -10.0))
DRIVEN = 4
EXPRESSION = 3
# Half the side of the handle's centre square, in widget pixels.
HANDLE_PX = 4
# The handle is drawn at a fixed size on screen: its rotation bar reaches 60 widget pixels right of
# the centre and its skew bar 50 left. A key position this many pixels off is clear of all of it,
# whatever the viewer's zoom.
CLEAR_PX = 60 + HANDLE_PX + 6
DRAG_PX = 40
BRIGHT = 150
MAX_GRAPH_ZOOM = 1.5

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, QPoint, QPointF, QRectF, Q_ARG, Qt, QTimer
    from PySide6.QtGui import QColor, QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QTreeWidget, QWidget

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    import knob_edit_common as ke
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _keepalive = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        network = None
        noise = None
        export = None
        transform = None
        ramp = None
        viewer = None
        stored = {}
        keys = ()
        frames = ()
        messages = []
        line_ends = ()

    S = Session()

    def translate():
        return S.transform.getParam("translate")

    def driver():
        return str(translate().getCurveDriver(0) or "")

    def driven():
        return bool(driver())

    def key_times():
        param = translate()
        times = []
        for i in range(param.getNumKeys(0)):
            found, t = param.getKeyTime(i, 0)
            times.append(t if found else None)
        return tuple(times)

    def values():
        return {f: translate().getValueAtTime(f, 0) for f in range(FIRST, LAST + 1)}

    def x_field():
        """The x spin box of translate, found by the knob's script name in its tool tip."""
        tag = "<b>translate</b>"
        found = []
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) == "SpinBox" and w.isVisible() and tag in w.toolTip():
                    found.append(w)
            except RuntimeError:
                continue
        found.sort(key=lambda w: w.mapToGlobal(QPoint(0, 0)).x())
        return found[0] if found else None

    def field_state():
        field = x_field()
        if field is None:
            return None
        return int(field.property("animation") or 0), field.isReadOnly()

    def root_graph():
        found = [v for v in gt.widgets_of("NodeGraph") if not v.objectName()]
        if found:
            _keepalive["root graph"] = found[0]
        return found[0] if found else None

    def export_lines():
        """The tool tips of the visible lines of the main graph drawn for exports."""
        graph = root_graph()
        tips = []
        for item in (graph.items() if graph is not None else []):
            try:
                if not item.isVisible():
                    continue
                tip = item.toolTip().replace("&nbsp;", " ")
            except RuntimeError:
                continue
            if "(driven)" in tip:
                tips.append(tip)
        return tips

    def export_line_colours():
        """The pen colours of the visible lines of the main graph drawn for exports."""
        graph = root_graph()
        colours = []
        for item in (graph.items() if graph is not None else []):
            try:
                if item.isVisible() and "(driven)" in item.toolTip():
                    colours.append(item.pen().color())
            except (RuntimeError, AttributeError):
                continue
        return colours

    def network_line_shown():
        """Whether the main graph shows exactly one export line, from the network to translate."""
        tips = export_lines()
        if not S.line_ends:
            S.line_ends = ("%s/%s" % (S.network.getScriptName(), S.export.getScriptName()),
                           "%s.translate" % S.transform.getLabel())
        return len(tips) == 1 and all(end in tips[0] for end in S.line_ends)

    def no_export_line():
        return not export_lines()

    def status_bar():
        win = sgu.main_window()
        return win.statusBar() if win is not None else None

    def on_message(text):
        if text:
            S.messages.append(str(text))

    def visible_viewer():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if found:
            _keepalive["gl"] = found[0]
        return found[0] if found else None

    def to_widget(gl, x, y):
        origin_x, origin_y, scale_x, scale_y = [float(v) for v in gl.property("natronCanonicalToWidget")]
        return QPointF(origin_x + x * scale_x, origin_y + y * scale_y)

    def handle_point(gl, x):
        centre = S.transform.getParam("center").get()
        ty = translate().getValue(1)
        return to_widget(gl, centre.x + x, centre.y + ty)

    def bright_near(image, p):
        count = 0
        for dx in range(-HANDLE_PX, HANDLE_PX + 1):
            for dy in range(-HANDLE_PX, HANDLE_PX + 1):
                x, y = int(round(p.x())) + dx, int(round(p.y())) + dy
                if 0 <= x < image.width() and 0 <= y < image.height() and gt.pixel(image, x, y).value() >= BRIGHT:
                    count += 1
        return count

    def grab(widget):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()

    def send_mouse(widget, kind, pos, button, buttons):
        pos = QPointF(pos)
        QApplication.sendEvent(widget, QMouseEvent(kind, pos, QPointF(widget.mapToGlobal(pos.toPoint())),
                                                   button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def open_root_panel(node):
        """Opens the settings panel of a node of the main graph, as the graph's Edit Settings does."""
        graph = sgu.show_root_graph(app)
        if graph is None:
            return False
        gt.close_all_panels()
        app.selectNode(node, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()
        return True

    def state_build():
        gt.section("build")
        S.transform = sgu.create(app, "Transform", 0, 0)
        require(S.transform.getScriptName() == "Transform1", "the Transform is Transform1 (%s)" % S.transform.getScriptName())
        for frame, value in KEYS:
            translate().setValueAtTime(value, frame, 0)
        S.keys = key_times()
        S.stored = values()
        S.ramp = sgu.create(app, "Ramp", 0, -200)
        for name in ("color0", "color1"):
            S.ramp.getParam(name).set(0.0, 0.0, 0.0, 1.0)
        check(S.transform.connectInput(0, S.ramp), "the Transform reads a black Ramp")
        S.viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(S.viewer is not None, "a Viewer node exists")
        if S.viewer.getInput(0) is not None:
            S.viewer.disconnectInput(0)
        check(S.viewer.connectInput(0, S.transform), "the Viewer shows the Transform")

        S.network = sgu.create(app, "CurveNetwork", 300, 0)
        S.noise = sgu.create(app, "curve_Noise", 0, -200, S.network)
        S.export = sgu.create(app, "curve_Export", 0, -100, S.network)
        S.noise.getParam("curveName").setValue(CURVE)
        S.noise.getParam("amplitude").setValue(AMPLITUDE)
        # Unscaled, one cell of noise over the range can stay near the keys at every frame;
        # normalized, its highest and lowest frames sit AMPLITUDE either side of zero.
        S.noise.getParam("normalize").setValue(True)
        check(cp.connect(S.noise, S.export, "in"), "Export reads Noise")
        S.export.getParam("targets").setValue("Transform1.translate.x")
        ok = yield ("until", driven, cp.WAIT_S)
        require(ok, "the export drives translate.x (driver %r)" % driver())
        check(driver().endswith(S.export.getScriptName()), "translate.x names the Export as its driver (%r)" % driver())
        ok = yield ("until", lambda: values() != S.stored, cp.WAIT_S)
        check(ok, "translate.x reads the noise, not its keys")
        check(not gt.node_error(S.export), "Export has no error (%r)" % gt.node_error(S.export))

    def state_graph():
        gt.section("graph")
        graph = sgu.show_root_graph(app)
        require(graph is not None, "the main graph is showing")
        ok = yield ("until", network_line_shown, cp.WAIT_S)
        check(ok, "the Node Graph draws one line from %s to %s (%r)"
              % (S.network.getScriptName(), S.transform.getScriptName(), export_lines()))
        driven = NatronEngine.natron.getSettings().getParam("drivenColor")
        want = QColor.fromRgbF(*[driven.getValue(d) for d in range(3)]).rgb()
        got = [c.rgb() for c in export_line_colours()]
        check(got and all(c == want for c in got),
              "the export line is drawn in the driven colour (%r, want %r)" % (got, want))
        # The network sits up and to the right so its line meets the Transform's body at a
        # slant, clear of the Transform's Mask arrow on its right side; the Viewer is below.
        S.network.setPosition(450, -300)
        S.viewer.setPosition(0, 200)
        S.transform.setPosition(0, 0)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        nodes = (S.ramp, S.transform, S.viewer, S.network)
        boxes = {}
        for node in nodes:
            x, y = node.getPosition()[0:2]
            w, h = node.getSize()[0:2]
            boxes[node.getScriptName()] = QRectF(x, y, w, h)
        rect = None
        for r in boxes.values():
            rect = QRectF(r) if rect is None else rect.united(r)
        rect = rect.adjusted(-80, -80, 80, 80)
        vp = graph.viewport()
        zoom = min(MAX_GRAPH_ZOOM, vp.width() / rect.width(), vp.height() / rect.height())
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn(rect.center())
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        view = graph.viewport().rect()
        for name, r in boxes.items():
            drawn = graph.mapFromScene(r).boundingRect()
            check(view.contains(drawn), "the graph view frames %s (%r in %r)" % (name, drawn, view))
        gt.shot("curve_export_driven_graph.png")

    def state_panel():
        gt.section("panel")
        check(open_root_panel(S.transform), "opened the Transform's panel")
        ok = yield ("until", lambda: field_state() == (DRIVEN, True), cp.WAIT_S)
        check(ok, "the x field is driven (animation 4) and read-only (%r)" % (field_state(),))
        field = x_field()
        check(field is not None and "Driven by" in field.toolTip(), "the x field's tool tip names its driver")
        yield ("sleep", SETTLE_MS)
        cp.check_fits("panel")
        gt.shot("curve_export_driven_panel.png")

    def state_overlay():
        gt.section("overlay")
        ok = yield ("until", gt.viewer_up, cp.WAIT_S)
        require(ok, "the viewer is up")
        py_viewer = app.getViewer(S.viewer.getScriptName())
        require(py_viewer is not None, "the viewer has a Python handle")
        driven_values = values()
        gl = visible_viewer()
        require(gl is not None, "the viewer is visible")

        def apart_px(f):
            return abs(handle_point(gl, driven_values[f]).x() - handle_point(gl, S.stored[f]).x())
        apart = [f for f in range(FIRST, LAST + 1) if apart_px(f) >= CLEAR_PX]
        report("NOTE frames whose driven handle is %d px from the keyed one: %r" % (CLEAR_PX, apart))
        require(len(apart) >= 2, "two frames put the driven handle clear of the keyed one")
        S.frames = (apart[0], apart[-1])
        for frame in S.frames:
            py_viewer.seek(frame)
            yield ("until", lambda f=frame: app.timelineGetTime() == f, cp.WAIT_S)
            yield ("sleep", RENDER_MS)
            gl = visible_viewer()
            require(gl is not None, "the viewer is visible")
            image = grab(gl)
            at_driven = bright_near(image, handle_point(gl, driven_values[frame]))
            at_stored = bright_near(image, handle_point(gl, S.stored[frame]))
            check(at_driven > 0 and at_stored == 0,
                  "frame %d: the handle is drawn at the driven x %.3f, not the key value %.3f (%d, %d bright pixels)"
                  % (frame, driven_values[frame], S.stored[frame], at_driven, at_stored))

        gt.section("overlay drag")
        frame = S.frames[0]
        py_viewer.seek(frame)
        yield ("sleep", RENDER_MS)
        gl = visible_viewer()
        status = status_bar()
        if status is not None:
            status.clearMessage()
        start = handle_point(gl, driven_values[frame])
        send_mouse(gl, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, 5):
            send_mouse(gl, QEvent.MouseMove, start + QPointF(DRAG_PX * i / 4.0, 0), Qt.NoButton, Qt.LeftButton)
        send_mouse(gl, QEvent.MouseButtonRelease, start + QPointF(DRAG_PX, 0), Qt.LeftButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        check(key_times() == S.keys, "the drag leaves the keys where they were (%r)" % (key_times(),))
        check(values() == driven_values, "the drag leaves the driven values alone")
        message = str(status.currentMessage()) if status is not None else ""
        check("driven" in message, "the refused drag says why in the status bar (%r)" % message)

    def knob_rows(snapshot):
        """(depth, text) of every row under Transform1's row."""
        rows = []

        def walk(items, depth):
            for item in items:
                rows.append((depth, item["text"]))
                walk(item["kids"], depth + 1)
        for top in snapshot:
            if top["text"] == S.transform.getLabel():
                walk(top["kids"], 1)
        return rows

    def tree_snapshot(tree):
        if tree is None:
            return []
        model = tree.model()

        def walk(parent):
            out = []
            for r in range(model.rowCount(parent)):
                index = model.index(r, 0, parent)
                out.append({"text": str(index.data() or ""), "kids": walk(index)})
            return out
        return walk(tree.rootIndex())

    def select_knob_row(tree, knob_label, text):
        """Makes the row named text under knob_label's row of the Transform the only selected one."""
        for top in range(tree.topLevelItemCount()):
            node_item = tree.topLevelItem(top)
            if node_item.text(0) != S.transform.getLabel():
                continue
            for k in range(node_item.childCount()):
                knob_item = node_item.child(k)
                if knob_item.text(0) != knob_label:
                    continue
                for c in range(knob_item.childCount()):
                    item = knob_item.child(c)
                    if item.text(0) == text:
                        tree.expandItem(node_item)
                        tree.expandItem(knob_item)
                        tree.selectionModel().clear()
                        tree.setCurrentItem(item, 0, QItemSelectionModel.SelectionFlag.ClearAndSelect | QItemSelectionModel.SelectionFlag.Rows)
                        QApplication.processEvents()
                        return item.isSelected()
        return False

    def driven_hue():
        colour = NatronEngine.natron.getSettings().getParam("drivenColor")
        return QColor.fromRgbF(*[colour.getValue(d) for d in range(3)]).hue()

    def state_curve_editor():
        gt.section("curve editor")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        yield ("sleep", SETTLE_MS)
        editors = gt.widgets_of("CurveEditor")
        trees = editors[0].findChildren(QTreeWidget) if editors else []
        _keepalive["curve editor"] = (editors[:1], trees[:1])
        rows = knob_rows(tree_snapshot(trees[0] if trees else None))
        report("NOTE curve editor rows of Transform1: %r" % rows)
        check(any(text.lower().startswith("translate") for _d, text in rows), "the curve editor lists translate")
        tree = trees[0] if trees else None
        label = translate().getLabel()
        selected = tree is not None and select_knob_row(tree, label, "x")
        check(selected, "selected the %s x row" % label)
        driven_values = values()
        view = cp.sample_view(lambda f: driven_values[f], FIRST, LAST)
        hue = driven_hue()

        def plotted():
            cp.press_frame_selected()
            return not cp.misses(cp.grab_plot(), view, hue, lambda f: driven_values[f], dx_px=HORIZONTAL_SLACK_PX)
        ok = yield ("until", plotted, cp.WAIT_S)
        missed = cp.misses(cp.grab_plot(), view, hue, lambda f: driven_values[f], dx_px=HORIZONTAL_SLACK_PX)
        check(ok, "the curve editor plots the driven values in the driven colour (frames missed %r)" % (missed,))
        cp.check_fits("curve editor")
        gt.shot("curve_export_driven_curve_editor.png")

    def state_dope_sheet():
        gt.section("dope sheet")
        views = gt.widgets_of("DopeSheetView")
        require(views, "found the Dope Sheet")
        pane = views[0]
        while pane is not None and gt.class_name(pane) != "TabWidget":
            pane = pane.parentWidget()
        require(pane is not None, "the Dope Sheet is in a pane")
        for bar in pane.findChildren(QWidget):
            if gt.class_name(bar) == "TabBar":
                for i in range(bar.count()):
                    if "dope" in bar.tabText(i).lower():
                        QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
        yield ("sleep", SETTLE_MS)
        trees = gt.widgets_of("HierarchyView")
        _keepalive["dope sheet"] = (views[:1], trees[:1])
        rows = knob_rows(tree_snapshot(trees[0] if trees else None))
        report("NOTE Dope Sheet rows of Transform1: %r" % rows)
        check(any(text.lower().startswith("translate") for _d, text in rows), "the Dope Sheet lists translate")
        gt.shot("curve_export_driven_dope_sheet.png")
        views = gt.widgets_of("DopeSheetView")
        QMetaObject.invokeMethod(views[0], "onSelectedAllTriggered")
        QApplication.processEvents()
        QMetaObject.invokeMethod(views[0], "deleteSelectedKeyframes")
        yield ("sleep", SETTLE_MS)
        check(key_times() == S.keys, "selecting every key and deleting leaves the driven keys (%r)" % (key_times(),))

    def state_menu():
        gt.section("menu")
        check(open_root_panel(S.transform), "opened the Transform's panel")
        ok = yield ("until", lambda: x_field() is not None, cp.WAIT_S)
        require(ok, "the x field is showing")

        def open_menu():
            field = x_field()
            centre = QPoint(field.width() // 2, field.height() // 2)
            QApplication.sendEvent(field, QContextMenuEvent(QContextMenuEvent.Mouse, centre, field.mapToGlobal(centre)))

        QTimer.singleShot(0, open_menu)
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, cp.WAIT_S)
        require(ok, "the x field's menu opened")
        popup = QApplication.activePopupWidget()
        _keepalive["menu"] = popup
        go_to = [a for a in popup.actions() if a.objectName() == "goToCurveNetwork"]
        check(len(go_to) == 1 and go_to[0].isEnabled(), "the menu has Go To Curve Network")
        yield ("sleep", SETTLE_MS)
        gt.shot("curve_export_driven_menu.png")
        if go_to:
            go_to[0].trigger()
        popup.close()
        yield ("until", lambda: QApplication.activePopupWidget() is None, cp.WAIT_S)
        graph = sgu.graph_of(S.network)
        ok = yield ("until", lambda: graph is not None and graph.isVisible(), cp.WAIT_S)
        check(ok, "Go To Curve Network shows the network's graph")
        selected = [n.getScriptName() for n in app.getSelectedNodes(S.network)]
        check(S.export.getScriptName() in selected, "Go To Curve Network selects the Export (%r)" % selected)

    def state_active():
        gt.section("active")
        S.export.getParam("active").setValue(False)
        ok = yield ("until", lambda: not driven(), cp.WAIT_S)
        check(ok, "with Active off, nothing drives translate.x")
        check(values() == S.stored, "with Active off, translate.x gives its keys' values bit for bit")
        check(key_times() == S.keys, "with Active off, the keys are where they were")
        ok = yield ("until", lambda: field_state() is not None and field_state()[0] != DRIVEN, cp.WAIT_S)
        check(ok and not field_state()[1], "with Active off, the x field is editable again (%r)" % (field_state(),))
        ok = yield ("until", no_export_line, cp.WAIT_S)
        check(ok, "with Active off, the Node Graph draws no export line (%r)" % export_lines())
        S.export.getParam("active").setValue(True)
        ok = yield ("until", driven, cp.WAIT_S)
        check(ok, "with Active on, the export drives translate.x again")
        ok = yield ("until", network_line_shown, cp.WAIT_S)
        check(ok, "with Active on, the Node Graph draws the line again (%r)" % export_lines())

    def state_delete():
        gt.section("delete")
        status = status_bar()
        require(status is not None, "the main window has a status bar")
        status.clearMessage()
        S.messages[:] = []
        status.messageChanged.connect(on_message)
        root = sgu.show_root_graph(app)
        require(root is not None, "the main graph is showing")
        app.selectNode(S.network, True)
        QApplication.processEvents()
        name = S.network.getScriptName()
        QMetaObject.invokeMethod(root, "deleteSelection", Qt.DirectConnection)
        ok = yield ("until", lambda: not driven(), cp.WAIT_S)
        check(ok, "deleting the network stops driving translate.x")
        yield ("sleep", SETTLE_MS)
        stopped = [m for m in S.messages if "stopped driving" in m]
        check(len(stopped) == 1, "deleting the network posts one status message (%r)" % S.messages)
        status.messageChanged.disconnect(on_message)
        check(values() == S.stored, "after the deletion translate.x gives its keys' values")
        ok = yield ("until", no_export_line, cp.WAIT_S)
        check(ok, "after the deletion the Node Graph draws no export line (%r)" % export_lines())

        gt.section("undo")
        check(ke.undo(), "undid the deletion")
        ok = yield ("until", lambda: app.getNode(name) is not None and driven(), cp.WAIT_S)
        check(ok, "undoing the deletion drives translate.x again (driver %r)" % driver())
        ok = yield ("until", lambda: field_state() is None or field_state() == (DRIVEN, True), cp.WAIT_S)
        check(ok, "the x field is driven and read-only again (%r)" % (field_state(),))
        ok = yield ("until", network_line_shown, cp.WAIT_S)
        check(ok, "undoing the deletion draws the line again (%r)" % export_lines())

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        ke.use_app(app)
        for name, state in (("build", state_build), ("graph", state_graph), ("panel", state_panel), ("overlay", state_overlay),
                            ("curve editor", state_curve_editor), ("dope sheet", state_dope_sheet),
                            ("menu", state_menu), ("active", state_active), ("delete", state_delete)):
            yield from guarded(name, state())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
