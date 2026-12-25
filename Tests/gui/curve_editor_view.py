"""The curve editor keeps its view while a Curve Network is edited, used at 1920x1080.

Builds Wave -> Noise -> Output and a lone Wave named swell of amplitude 3 inside a Curve Network,
then checks, on the curve editor's view rect and its drawn curves:
  build    the network comes with exactly one Curve Viewer, Hide Inputs on, reading the Output on
           input 1, and the Output's curves are drawn with no row of the editor selected; the
           viewer's pipes are drawn only while it is selected;
  stable   adding a node, opening and closing panels, deleting a node and cooking leave the
           network's rows, the drawn curves and their colours and the view as they were;
  viewer   number keys in the curve editor switch the shown input and frame it, a number key on
           the node graph connects the selected node to that input and shows it, and a curve keeps
           its colour whichever node shows it; a second Curve Viewer is refused from Python and
           missing from the Tab menu, and Backspace deletes the nodes selected with the viewer but
           not the viewer;
  locks    Alt+2 locks input 2 to the selected Wave and undoes, 2 with Noise selected then shows
           the Wave, the tile reads the lock line, and Alt+Shift+2 frees input 2 again;
  unbounded panning the editor to frames 400-500, far past the project range, draws the Wave's own
           values there at full colour, with no cook reframing the view; a Wave limited to the
           project range draws its held value there, dimmed; a middle-button drag past the frames
           cooked cooks more and draws them;
  insert   in a second network whose viewer was deleted from Python, a Curve Viewer created with
           Noise selected reads Noise without cutting Noise's link to the Output;
  colours  the viewer shows an Output that merges three curves, each drawn well above the plot's
           background in luminance.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_editor_view.py <Natron binary>

Shots: curve_editor_view_viewer.png (the Curve Viewer showing its second input),
curve_editor_view_locked.png (the viewer's tile with input 2 locked to the Wave),
curve_editor_view_unbounded.png (the Wave at frames 400 to 500) and curve_editor_view_output.png
(the viewer showing the Output's three curves).
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 400
FPS = 24.0
FIRST, LAST = 1, 25
SWELL_AMPLITUDE = 3.0
RECT_TOLERANCE = 1e-6
PAN_FIRST, PAN_LAST = 400.0, 500.0
PAN_FRAMES = tuple(range(405, 500, 10))
UNDIMMED = 0.8
RANGE_PROJECT, RANGE_UNBOUNDED = 0, 2
VIEWER_ID = "curve_Viewer"
MIN_CONTRAST = 3.0

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, QRectF, Qt, Q_ARG, Q_RETURN_ARG
    from PySide6.QtGui import QColor, QMouseEvent
    from PySide6.QtWidgets import QApplication, QGraphicsTextItem

    import NatronEngine

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sgu
    import tabtabtab_natron
    import curve_plot_util as cp
    from curve_editor_rows import any_row_selected, curve_rows, curves_text, viewed_name
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _node_keepalive = []

    def hold(node):
        _node_keepalive.append(node)
        return node

    def children_of(group, plugin_id):
        found = [n for n in group.getChildren() if n.getPluginID() == plugin_id]
        _node_keepalive.extend(found)
        return found

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        network = None
        wave = None
        noise = None
        output = None
        swell = None
        viewer = None
        wave_colour = None

    S = Session()

    def shown_rect():
        widget = cp.curve_widget()
        if widget is None:
            return None
        rect = QMetaObject.invokeMethod(widget, "shownRect", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"))
        return [float(v) for v in rect] if rect else None

    def drawn():
        """{curve name: colour} of the curves the editor draws."""
        widget = cp.curve_widget()
        if widget is None:
            return {}
        pairs = QMetaObject.invokeMethod(widget, "drawnCurves", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"))
        return dict(str(p).split("=", 1) for p in (pairs or []))

    def network_rows():
        return sorted(curve_rows(S.network) or [])

    def same_rect(a, b):
        return a is not None and b is not None and all(abs(p - q) <= RECT_TOLERANCE * max(1.0, abs(p)) for p, q in zip(a, b))

    def editor_state():
        return shown_rect(), network_rows(), drawn()

    def check_unchanged(state, before):
        rect, rows, curves = editor_state()
        check(rows == before[1], "%s: the network's rows are unchanged (%r, were %r)" % (state, rows, before[1]))
        check(curves == before[2], "%s: the drawn curves and colours are unchanged (%r, were %r)" % (state, curves, before[2]))
        check(same_rect(rect, before[0]), "%s: the view is unchanged (%r, was %r)" % (state, rect, before[0]))

    def viewer_pipe_drawn(network, viewer):
        """Whether the pipe into the viewer's input 1 is drawn. The graph is found again on each
        call: a wrapper held across a yield is marked deleted."""
        graph = sgu.graph_of(network)
        return graph is not None and pg.pipe_end(graph, viewer, "input1") is not None

    def tile_texts(network, viewer):
        """The texts the graph draws around the viewer's tile."""
        graph = sgu.graph_of(network)
        if graph is None:
            return []
        x, y = viewer.getPosition()[0:2]
        w, h = viewer.getSize()[0:2]
        area = graph.mapFromScene(QRectF(x - 60, y - 60, w + 120, h + 200)).boundingRect()
        return [item.toPlainText() for item in graph.items(area) if isinstance(item, QGraphicsTextItem)]

    def lock_of(number):
        return S.viewer.getParam("lockedInput%d" % number).getValue()

    def label_of(viewer):
        return viewer.getParam("label").getValue()

    def lock_line(number, node):
        return "Locked input %d to %s" % (number, node.getScriptName())

    def shown_input():
        return S.viewer.getParam("shownInput").getValue()

    def press_on_graph(node, key, modifiers=Qt.NoModifier, network=None):
        """Selects node alone in the network's graph and presses key on the graph. A generator."""
        network = network or S.network
        graph = sgu.graph_of(network)
        require(graph is not None, "the network's graph is open")
        ok = yield from sgu.focus_graph(graph)
        require(ok, "the network's graph is focused in an active window")
        app.selectNode(node, True)
        QApplication.processEvents()
        sgu.key_click(sgu.graph_of(network), key, modifiers)
        QApplication.processEvents()

    def relative_luminance(colour):
        def linear(c):
            return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
        return 0.2126 * linear(colour.redF()) + 0.7152 * linear(colour.greenF()) + 0.0722 * linear(colour.blueF())

    def background_luminance(image):
        """The median luminance over a grid of the plot's pixels: curves, grid and labels cover
        far fewer pixels than the background does."""
        found = sorted(relative_luminance(QColor(image.pixel(x, y)))
                       for x in range(0, image.width(), max(1, image.width() // 40))
                       for y in range(0, image.height(), max(1, image.height() // 30)))
        return found[len(found) // 2] if found else None

    def press_on_editor(key):
        widget = cp.curve_widget()
        require(widget is not None, "found the curve editor's plot")
        widget.setFocus()
        sgu.key_click(widget, key)
        QApplication.processEvents()

    def state_build():
        gt.section("build")
        S.network = hold(sgu.create(app, "CurveNetwork", 0, 0))
        yield from pg.show_builder(app, S.network)
        outputs = children_of(S.network, "curve_Output")
        require(len(outputs) == 1, "the network has an Output")
        S.output = outputs[0]
        viewers = children_of(S.network, VIEWER_ID)
        require(len(viewers) == 1, "a new network has exactly one Curve Viewer (%d)" % len(viewers))
        S.viewer = viewers[0]
        check(sgu.input_source(S.viewer, "input1") == S.output.getScriptName(),
              "the Curve Viewer's input 1 reads the Output (%r)" % (sgu.input_source(S.viewer, "input1"),))
        check(shown_input() == 1, "the Curve Viewer shows input 1 (%r)" % (shown_input(),))
        check(bool(S.viewer.getParam("hideInputs").getValue()), "the Curve Viewer hides its inputs by default")
        S.wave = hold(sgu.create(app, "curve_Wave", 0, -300, S.network))
        S.noise = hold(sgu.create(app, "curve_Noise", 0, -150, S.network))
        S.swell = hold(sgu.create(app, "curve_Wave", 300, -300, S.network))
        S.output.setPosition(0, 0)
        S.swell.getParam("curveName").setValue("swell")
        S.swell.getParam("amplitude").setValue(SWELL_AMPLITUDE)
        check(S.noise.connectInput(0, S.wave), "Noise reads Wave")
        check(S.output.connectInput(0, S.noise), "Output reads Noise")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        check(viewed_name(S.network) == S.output.getScriptName(),
              "the network views its Output by default (%r)" % (viewed_name(S.network),))
        ok = yield ("until", lambda: network_rows() == ["noise", "wave"], cp.WAIT_S)
        check(ok, "the network's row shows the Output's curves with no panel open (%r)" % (network_rows(),))
        check(not any_row_selected(), "no row of the curve editor is selected")
        ok = yield ("until", lambda: sorted(drawn()) == ["noise", "wave"], cp.WAIT_S)
        check(ok, "the viewed Output's curves are drawn with no row selected (%r)" % (drawn(),))
        check(not any_row_selected(), "drawing them selects no row")
        cp.check_fits("build")

        app.clearSelection(S.network)
        QApplication.processEvents()
        ok = yield ("until", lambda: not viewer_pipe_drawn(S.network, S.viewer), cp.WAIT_S)
        check(ok, "the Curve Viewer's pipe from the Output is hidden while the viewer is not selected")
        app.selectNode(S.viewer, True)
        QApplication.processEvents()
        ok = yield ("until", lambda: viewer_pipe_drawn(S.network, S.viewer), cp.WAIT_S)
        check(ok, "the Curve Viewer's pipe from the Output is drawn while the viewer is selected")
        app.selectNode(S.noise, True)
        QApplication.processEvents()
        ok = yield ("until", lambda: not viewer_pipe_drawn(S.network, S.viewer), cp.WAIT_S)
        check(ok, "selecting another node hides the Curve Viewer's pipe again")
        app.clearSelection(S.network)
        QApplication.processEvents()

    def state_stable():
        gt.section("stable")
        press_on_editor(Qt.Key_A)
        before = editor_state()
        require(before[0] is not None, "read the curve editor's view")
        report("NOTE view before the edits: %r, curves %r" % (before[0], before[2]))

        lag = hold(sgu.create(app, "curve_Lag", 300, -150, S.network))
        ok = yield ("until", lambda: bool(children_of(S.network, "curve_Lag")), cp.WAIT_S)
        check(ok, "added a Lag")
        check_unchanged("adding a node", before)

        check(cp.open_panel(app, S.network, lag, only=False), "opened Lag's panel")
        ok = yield ("until", lambda: bool(cp.visible_panels()), cp.WAIT_S)
        check(ok, "Lag's panel is shown")
        check(cp.open_panel(app, S.network, S.wave, only=False), "opened Wave's panel")
        ok = yield ("until", lambda: len(cp.visible_panels()) >= 2, cp.WAIT_S)
        check(ok, "Wave's panel is shown too")
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        check_unchanged("opening panels of nodes in the network", before)

        gt.close_all_panels()
        ok = yield ("until", lambda: not cp.visible_panels(), cp.WAIT_S)
        check(ok, "closed the panels")
        check_unchanged("closing the panels", before)

        lag.destroy()
        ok = yield ("until", lambda: not children_of(S.network, "curve_Lag"), cp.WAIT_S)
        check(ok, "deleted the Lag")
        check_unchanged("deleting a node", before)

        image = cp.grab_plot()
        seed = S.noise.getParam("seed")
        seed.setValue(seed.getValue() + 1)
        ok = yield ("until", lambda: curves_text(S.network) == "Curves" and cp.grab_plot() != image, cp.WAIT_S)
        check(ok, "a seed edit cooks the noise again and redraws it")
        check_unchanged("a cook", before)
        S.wave_colour = before[2].get("wave")

    def wave_at(frame):
        return math.sin(2.0 * math.pi * frame / FPS)

    class RectView:
        """Maps (frame, value) to a pixel of the plot for the rect the editor shows now."""

        def __init__(self, rect):
            self.left, self.bottom, self.right, self.top = rect

        def pixel(self, image, frame, value):
            x = (frame - self.left) / (self.right - self.left) * image.width()
            y = (self.top - value) / (self.top - self.bottom) * image.height()
            return x, y

    def brightness(view, value_at, frames):
        """The median over frames of the brightest pixel near the plot's point there."""
        image = cp.grab_plot()
        found = []
        for frame in frames:
            x, y = view.pixel(image, frame, value_at(frame))
            found.append(max(QColor(image.pixel(min(max(round(x) + dx, 0), image.width() - 1),
                                                min(max(round(y) + dy, 0), image.height() - 1))).value()
                             for dx in (-1, 0, 1) for dy in range(-cp.TOLERANCE_PX, cp.TOLERANCE_PX + 1)))
        return sorted(found)[len(found) // 2]

    def show_frames(left, right):
        widget = cp.curve_widget()
        require(widget is not None, "found the curve editor's plot")
        QMetaObject.invokeMethod(widget, "showFrames", Qt.DirectConnection, Q_ARG(float, left), Q_ARG(float, right))
        QApplication.processEvents()

    def middle_drag(from_x, to_x):
        """Pans the editor as a middle-button drag between two fractions of its width does."""
        widget = cp.curve_widget()
        require(widget is not None, "found the curve editor's plot")
        y = widget.height() / 2.0
        first = QPointF(from_x * widget.width(), y)
        last = QPointF(to_x * widget.width(), y)
        steps_count = 8

        def send(kind, pos, button, buttons):
            QApplication.sendEvent(widget, QMouseEvent(kind, pos, QPointF(widget.mapToGlobal(pos.toPoint())),
                                                       button, buttons, Qt.NoModifier))

        send(QEvent.MouseMove, first, Qt.NoButton, Qt.NoButton)
        send(QEvent.MouseButtonPress, first, Qt.MiddleButton, Qt.MiddleButton)
        for i in range(1, steps_count + 1):
            send(QEvent.MouseMove, first + (last - first) * (i / steps_count), Qt.NoButton, Qt.MiddleButton)
        send(QEvent.MouseButtonRelease, last, Qt.MiddleButton, Qt.NoButton)
        QApplication.processEvents()

    def state_unbounded():
        gt.section("unbounded")
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        require(network_rows() == ["wave"], "the editor shows the Wave (%r)" % (network_rows(),))
        range_knob = S.wave.getParam("curveRange")
        check(range_knob.getValue() == RANGE_UNBOUNDED, "the Wave's range is Unbounded by default (%r)" % range_knob.getValue())
        press_on_editor(Qt.Key_A)
        inside = tuple(range(FIRST + 2, LAST, 2))
        ok = yield ("until", lambda: shown_rect() is not None and cp.draws(RectView(shown_rect()), wave_at, inside), cp.WAIT_S)
        check(ok, "the Wave is drawn at its values over the project range")
        full = brightness(RectView(shown_rect()), wave_at, inside)

        show_frames(PAN_FIRST, PAN_LAST)
        panned = shown_rect()
        check(panned is not None and abs(panned[0] - PAN_FIRST) < 1.0 and abs(panned[2] - PAN_LAST) < 1.0,
              "the editor shows frames 400 to 500 (%r)" % (panned,))
        ok = yield ("until", lambda: cp.draws(RectView(shown_rect()), wave_at, PAN_FRAMES), cp.WAIT_S)
        image = cp.grab_plot()
        check(ok, "the Wave's own values are drawn at frames 400 to 500 (missed %r)" %
              (cp.misses(image, RectView(shown_rect()), cp.plot_hue(image), wave_at, PAN_FRAMES),))
        check(bool(cp.misses(image, RectView(shown_rect()), cp.plot_hue(image), lambda f: wave_at(f + 6.0), PAN_FRAMES)),
              "the check tells a wave a quarter period later apart")
        ok = yield ("until", lambda: curves_text(S.network) == "Curves", cp.WAIT_S)
        check(ok, "the cook is done (%r)" % (curves_text(S.network),))
        check(same_rect(shown_rect(), panned), "the cook leaves the view as it was (%r, was %r)" % (shown_rect(), panned))
        unbounded_brightness = brightness(RectView(shown_rect()), wave_at, PAN_FRAMES)
        check(unbounded_brightness >= UNDIMMED * full,
              "the Wave is drawn untinted past the project range (brightness %d, %d inside)" % (unbounded_brightness, full))
        gt.shot("curve_editor_view_unbounded.png")

        range_knob.setValue(RANGE_PROJECT)
        held = wave_at(LAST)
        rect = RectView(shown_rect())
        # A tinted line may be too dim for the hue test, so it is told from the empty plot beside it.
        away = held + (0.3 if held < 0.0 else -0.3) * (rect.top - rect.bottom)

        def held_tinted():
            line = brightness(rect, lambda f: held, PAN_FRAMES)
            return brightness(rect, lambda f: away, PAN_FRAMES) < line < UNDIMMED * full

        ok = yield ("until", held_tinted, cp.WAIT_S)
        check(ok, "a Wave over the project range holds its last value past it, drawn tinted "
              "(brightness %d on the held value, %d beside it, %d inside)" %
              (brightness(rect, lambda f: held, PAN_FRAMES), brightness(rect, lambda f: away, PAN_FRAMES), full))
        range_knob.setValue(RANGE_UNBOUNDED)
        ok = yield ("until", lambda: cp.draws(RectView(shown_rect()), wave_at, PAN_FRAMES), cp.WAIT_S)
        check(ok, "the Unbounded Wave draws its values again")

        middle_drag(0.6, 0.3)
        dragged = shown_rect()
        check(dragged is not None and dragged[2] > PAN_LAST + 20.0,
              "the middle-button drag pans past frame 520 (%r)" % (dragged,))
        later = tuple(f + 25 for f in PAN_FRAMES)
        ok = yield ("until", lambda: cp.draws(RectView(shown_rect()), wave_at, later), cp.WAIT_S)
        check(ok, "the frames the drag reveals are cooked and drawn at the Wave's values")
        check(same_rect(shown_rect(), dragged), "cooking them leaves the view as it was (%r, was %r)" % (shown_rect(), dragged))

    def state_viewer():
        gt.section("viewer")
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        S.viewer.disconnectInput(sgu.input_index(S.viewer, "input1"))
        ok = yield ("until", lambda: network_rows() == [], cp.WAIT_S)
        check(ok, "the Curve Viewer with nothing on its shown input shows no curves (%r)" % (network_rows(),))
        check(cp.connect(S.wave, S.viewer, "input1"), "the Curve Viewer's input 1 reads Wave")
        ok = yield ("until", lambda: network_rows() == ["wave"], cp.WAIT_S)
        check(ok, "the Curve Viewer shows input 1, Wave (%r)" % (network_rows(),))
        ok = yield ("until", lambda: "wave" in drawn(), cp.WAIT_S)
        check(ok and drawn().get("wave") == S.wave_colour,
              "the wave keeps the colour it had under the Output (%r, was %r)" % (drawn().get("wave"), S.wave_colour))
        check(S.viewer.showPort("input2"), "revealed the Curve Viewer's input 2")
        check(cp.connect(S.swell, S.viewer, "input2"), "the Curve Viewer's input 2 reads swell")
        check(network_rows() == ["wave"], "connecting another input leaves input 1 shown")

        before = shown_rect()
        press_on_editor(Qt.Key_2)
        check(shown_input() == 2, "2 in the curve editor shows input 2")
        ok = yield ("until", lambda: network_rows() == ["swell"], cp.WAIT_S)
        check(ok, "the network's row shows swell (%r)" % (network_rows(),))
        ok = yield ("until", lambda: sorted(drawn()) == ["swell"], cp.WAIT_S)
        check(ok, "the Curve Viewer's shown input, swell, is the only curve drawn (%r)" % (drawn(),))
        ok = yield ("until", lambda: shown_rect() is not None and shown_rect()[3] >= 0.9 * SWELL_AMPLITUDE, cp.WAIT_S)
        check(ok, "the view is framed on swell (%r, was %r)" % (shown_rect(), before))
        check(not same_rect(shown_rect(), before), "the view changed with the shown input")
        gt.shot("curve_editor_view_viewer.png")

        press_on_editor(Qt.Key_1)
        ok = yield ("until", lambda: network_rows() == ["wave"], cp.WAIT_S)
        check(ok, "1 in the curve editor shows Wave again (%r)" % (network_rows(),))
        ok = yield ("until", lambda: shown_rect() is not None and shown_rect()[3] < 0.9 * SWELL_AMPLITUDE, cp.WAIT_S)
        check(ok, "the view is framed on the wave (%r)" % (shown_rect(),))

        yield from press_on_graph(S.noise, Qt.Key_3)
        check(shown_input() == 3, "3 on the node graph shows input 3")
        check(sgu.input_source(S.viewer, "input3") == S.noise.getScriptName(),
              "3 on the node graph connects the selected Noise to input 3 (%r)" % (sgu.input_source(S.viewer, "input3"),))
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        ok = yield ("until", lambda: network_rows() == ["noise", "wave"], cp.WAIT_S)
        check(ok, "the network's row shows Noise's curves (%r)" % (network_rows(),))
        ok = yield ("until", lambda: "wave" in drawn(), cp.WAIT_S)
        check(ok and drawn().get("wave") == S.wave_colour,
              "the wave keeps its colour under Noise (%r, was %r)" % (drawn().get("wave"), S.wave_colour))

        refused = None
        try:
            refused = app.createNode(VIEWER_ID, -1, S.network,
                                     {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)})
        except Exception:
            report("NOTE creating a second Curve Viewer raised: %s" % traceback.format_exc().strip().splitlines()[-1])
        check(refused is None, "creating a second Curve Viewer from Python is refused")
        QApplication.processEvents()
        check(len(children_of(S.network, VIEWER_ID)) == 1,
              "the network still has one Curve Viewer (%d)" % len(children_of(S.network, VIEWER_ID)))

        graph = sgu.graph_of(S.network)
        require(graph is not None, "the network's graph is open")
        # The graph shares its pane with the curve editor, and Tab only reaches a graph on screen.
        require(sgu.show_view(app, graph), "the network's graph is at the front")
        popup, _line_edit, _view = yield from sgu.open_tab_menu(sgu.graph_of(S.network))
        require(popup is not None, "Tab opens the menu in the network's graph")
        ids = [i for i in sgu.listed_plugin_ids(tabtabtab_natron) if i]
        check(bool(ids), "the Tab menu lists curve nodes")
        check(VIEWER_ID not in ids, "the Tab menu offers no second Curve Viewer")
        sgu.close_tab_menu(popup)

        lag = hold(sgu.create(app, "curve_Lag", 300, 150, S.network))
        graph = sgu.graph_of(S.network)
        require(graph is not None, "the network's graph is open")
        ok = yield from sgu.focus_graph(graph)
        require(ok, "the network's graph is focused in an active window")
        app.selectNode(S.viewer, True)
        app.selectNode(lag, False)
        QApplication.processEvents()
        sgu.key_click(sgu.graph_of(S.network), Qt.Key_Backspace)
        QApplication.processEvents()
        ok = yield ("until", lambda: not children_of(S.network, "curve_Lag"), cp.WAIT_S)
        check(ok, "Backspace deletes the Lag selected with the Curve Viewer")
        check(len(children_of(S.network, VIEWER_ID)) == 1, "Backspace leaves the Curve Viewer in place")
        check(sgu.input_source(S.viewer, "input3") == S.noise.getScriptName() and shown_input() == 3,
              "the Curve Viewer still shows Noise on input 3")
        cp.check_fits("viewer")

    def state_locks():
        gt.section("locks")
        wave_line = lock_line(2, S.wave)
        check(lock_of(2) == "", "input 2 starts unlocked (%r)" % (lock_of(2),))
        yield from press_on_graph(S.wave, Qt.Key_2, Qt.AltModifier)
        check(lock_of(2) == S.wave.getScriptName(), "Alt+2 locks input 2 to the selected Wave (%r)" % (lock_of(2),))
        check(sgu.input_source(S.viewer, "input2") == S.wave.getScriptName(),
              "locking connects Wave to input 2 (%r)" % (sgu.input_source(S.viewer, "input2"),))
        check(shown_input() == 2, "locking shows input 2 (%r)" % (shown_input(),))
        check(wave_line in label_of(S.viewer), "the viewer's label has the lock line (%r)" % (label_of(S.viewer),))

        text = pg.trigger_edit("undo")
        check("lock viewer input 2" in text.replace("&", "").lower(), "the Edit menu undoes the lock (%r)" % text)
        check(lock_of(2) == "", "undo frees input 2 (%r)" % (lock_of(2),))
        check(sgu.input_source(S.viewer, "input2") == S.swell.getScriptName(),
              "undo gives input 2 back to swell (%r)" % (sgu.input_source(S.viewer, "input2"),))
        check(shown_input() == 3, "undo shows input 3 again (%r)" % (shown_input(),))
        check(wave_line not in label_of(S.viewer), "undo takes the lock line off the label (%r)" % (label_of(S.viewer),))
        text = pg.trigger_edit("redo")
        check("lock viewer input 2" in text.replace("&", "").lower(), "the Edit menu redoes the lock (%r)" % text)
        check(lock_of(2) == S.wave.getScriptName(), "redo locks input 2 to Wave again (%r)" % (lock_of(2),))

        press_on_editor(Qt.Key_3)
        check(shown_input() == 3, "3 in the curve editor shows input 3")
        yield from press_on_graph(S.noise, Qt.Key_2)
        check(shown_input() == 2, "2 on the node graph shows input 2 (%r)" % (shown_input(),))
        check(sgu.input_source(S.viewer, "input2") == S.wave.getScriptName(),
              "2 with Noise selected recalls the locked Wave, not Noise (%r)" % (sgu.input_source(S.viewer, "input2"),))
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        ok = yield ("until", lambda: network_rows() == ["wave"], cp.WAIT_S)
        check(ok, "the editor shows the Wave (%r)" % (network_rows(),))
        check(("Viewing: " + S.wave.getLabel()) in label_of(S.viewer) and wave_line in label_of(S.viewer),
              "the viewer's label reads what it views and the lock (%r)" % (label_of(S.viewer),))
        graph = sgu.graph_of(S.network)
        require(graph is not None, "the network's graph is open")
        pg.frame(graph, S.viewer)
        ok = yield ("until", lambda: any(wave_line in t for t in tile_texts(S.network, S.viewer)), cp.WAIT_S)
        check(ok, "the viewer's tile shows the lock line (%r)" % (tile_texts(S.network, S.viewer),))
        gt.shot("curve_editor_view_locked.png")

        yield from press_on_graph(S.noise, Qt.Key_2, Qt.AltModifier | Qt.ShiftModifier)
        check(lock_of(2) == "", "Alt+Shift+2 frees input 2 (%r)" % (lock_of(2),))
        ok = yield ("until", lambda: not any(wave_line in t for t in tile_texts(S.network, S.viewer)), cp.WAIT_S)
        check(ok and wave_line not in label_of(S.viewer), "the lock line leaves the tile (%r)" % (label_of(S.viewer),))
        yield from press_on_graph(S.noise, Qt.Key_2)
        check(sgu.input_source(S.viewer, "input2") == S.noise.getScriptName(),
              "with input 2 free, 2 connects the selected Noise to it (%r)" % (sgu.input_source(S.viewer, "input2"),))

        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        press_on_editor(Qt.Key_1)
        ok = yield ("until", lambda: network_rows() == ["wave"], cp.WAIT_S)
        check(ok, "1 in the curve editor shows Wave (%r)" % (network_rows(),))
        cp.check_fits("locks")

    def state_insert():
        gt.section("insert")
        network = hold(sgu.create(app, "CurveNetwork", 400, 0))
        yield from pg.show_builder(app, network)
        outputs = children_of(network, "curve_Output")
        viewers = children_of(network, VIEWER_ID)
        require(len(outputs) == 1 and len(viewers) == 1, "the second network has an Output and a Curve Viewer")
        output = outputs[0]
        wave = hold(sgu.create(app, "curve_Wave", 0, -300, network))
        noise = hold(sgu.create(app, "curve_Noise", 0, -150, network))
        check(noise.connectInput(0, wave), "the second network's Noise reads its Wave")
        check(output.connectInput(0, noise), "the second network's Output reads its Noise")
        viewers[0].destroy()
        ok = yield ("until", lambda: not children_of(network, VIEWER_ID), cp.WAIT_S)
        check(ok, "deleted the second network's Curve Viewer from Python")

        graph = sgu.graph_of(network)
        require(graph is not None, "the second network's graph is open")
        ok = yield from sgu.focus_graph(graph)
        require(ok, "the second network's graph is focused in an active window")
        app.selectNode(noise, True)
        QApplication.processEvents()
        viewer = app.createNode(VIEWER_ID, -1, network,
                                {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False),
                                 "CreateNodeArgsPropAutoConnect": NatronEngine.BoolNodeCreationProperty(True)})
        require(viewer is not None, "a network without a Curve Viewer takes a new one")
        hold(viewer)
        QApplication.processEvents()
        check(sgu.input_source(viewer, "input1") == noise.getScriptName(),
              "the new Curve Viewer reads the selected Noise (%r)" % (sgu.input_source(viewer, "input1"),))
        check(output.getInput(0) is not None and output.getInput(0).getScriptName() == noise.getScriptName(),
              "the Output still reads Noise: the viewer is not spliced into Noise's link")
        check(noise.getInput(0) is not None and noise.getInput(0).getScriptName() == wave.getScriptName(),
              "Noise still reads Wave")

    def state_colours():
        gt.section("colours")
        merge = hold(sgu.create(app, "curve_Merge", 150, -75, S.network))
        check(cp.connect(S.noise, merge, "in"), "Merge's first input reads Noise")
        merge.showPort("in1")
        check(cp.connect(S.swell, merge, "in1"), "Merge's second input reads swell")
        S.output.disconnectInput(0)
        check(S.output.connectInput(0, merge), "the Output reads the Merge")
        S.viewer.disconnectInput(sgu.input_index(S.viewer, "input1"))
        check(cp.connect(S.output, S.viewer, "input1"), "the Curve Viewer's input 1 reads the Output again")
        check(cp.make_curve_editor_current(), "the curve editor is at the front")
        press_on_editor(Qt.Key_1)
        names = ["noise", "swell", "wave"]
        ok = yield ("until", lambda: network_rows() == names and sorted(drawn()) == names, cp.WAIT_S)
        check(ok, "the Curve Viewer shows the Output's three curves (%r, drawn %r)" % (network_rows(), sorted(drawn())))
        press_on_editor(Qt.Key_A)
        ok = yield ("until", lambda: sorted(cp.plot_colours()) == names, cp.WAIT_S)
        check(ok, "the editor reports the colour of every drawn curve (%r)" % (sorted(cp.plot_colours()),))
        colours = cp.plot_colours()
        check(len({c.name() for c in colours.values()}) == len(colours),
              "each curve has its own colour (%r)" % ({n: c.name() for n, c in colours.items()},))
        background = background_luminance(cp.grab_plot())
        require(background is not None, "read the plot's background")
        for name, colour in sorted(colours.items()):
            luminance = relative_luminance(colour)
            contrast = (luminance + 0.05) / (background + 0.05)
            check(contrast >= MIN_CONTRAST,
                  "%s is drawn well above the background (%s, luminance %.3f, background %.3f, contrast %.2f)" %
                  (name, colour.name(), luminance, background, contrast))
        gt.shot("curve_editor_view_output.png")
        cp.check_fits("colours")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("build", state_build), ("stable", state_stable), ("viewer", state_viewer),
                            ("locks", state_locks), ("unbounded", state_unbounded), ("insert", state_insert),
                            ("colours", state_colours)):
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
