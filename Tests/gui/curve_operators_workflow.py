"""Curve operators inside a Curve Network, used at 1920x1080.

Builds Wave -> Lag -> Math -> Output, and three Waves mixed by a Layer Mix whose third input is
revealed through the node's Show Port menu. The curve editor's plots of Lag, Math and Layer Mix are
read against values worked out here from the wave's formula and each operator's documented rule:
Lag's first-order response, reaching 90% of a step in Lag, sampled once per frame; Math's
(value + Pre Add) * Multiply + Post Add; Layer Mix's Override, (1 - weight) * below + weight *
layer, applied layer by layer.

A plot is read off the pixels of the curve editor, so values agree to a few pixels, not exactly.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_operators_workflow.py <Natron binary>

Shots, one per state: curve_operators_network.png (the operator network) and
curve_operators_layer_mix_panel.png (the Layer Mix panel).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 400
SETTLE_MS = 500
ICON_TOLERANCE = 0.5
FPS = 24.0
FIRST, LAST = 1, 25
LAG = 0.25
MULTIPLY = 2.0
POST_ADD = 0.5
LAYER_AMPLITUDES = (1.0, 2.0, 3.0)
LAYER_WEIGHTS = (0.5, 0.25)
REVEALED = "in2"
LAYER_LABELS = ("Layer Count", "Weight", "Mode")

try:
    import math

    from PySide6.QtCore import QRectF
    from PySide6.QtWidgets import QLabel

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from curve_editor_rows import curve_rows, view
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _node_keepalive = []

    def wave(amplitude=1.0):
        """The Wave node's sine at its defaults: a period of one second, no phase, bias or offset."""
        return lambda frame: amplitude * math.sin(2.0 * math.pi * frame / FPS)

    def lagged(value_at):
        """Lag's response to value_at sampled once per frame, which holds each sample until the
        next: the lag in seconds is LAG * FPS samples."""
        a = math.exp(-math.log(10.0) / (LAG * FPS))
        values = {}
        y = value_at(FIRST)
        for frame in range(FIRST, LAST + 1):
            x = value_at(frame)
            if frame > FIRST:
                y = x + (y - x) * a
            values[frame] = y
        return lambda frame: values[frame]

    def mathed(value_at):
        return lambda frame: value_at(frame) * MULTIPLY + POST_ADD

    def layer_mixed():
        def value_at(frame):
            value = wave(LAYER_AMPLITUDES[0])(frame)
            for amplitude, weight in zip(LAYER_AMPLITUDES[1:], LAYER_WEIGHTS):
                value = (1.0 - weight) * value + weight * wave(amplitude)(frame)
            return value
        return value_at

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
        lag = None
        math_node = None
        layer_waves = ()
        layer_mix = None

    S = Session()

    def state_network():
        gt.section("operator network")
        S.network = sgu.create(app, "CurveNetwork", 0, 0)
        graph = yield from pg.show_builder(app, S.network)
        outputs = children_of(S.network, "curve_Output")
        require(len(outputs) == 1, "the network has an Output")
        output = outputs[0]
        S.wave = sgu.create(app, "curve_Wave", 0, -300, S.network)
        S.lag = sgu.create(app, "curve_Lag", 0, -200, S.network)
        S.math_node = sgu.create(app, "curve_Math", 0, -100, S.network)
        output.setPosition(0, 0)
        check(cp.connect(S.wave, S.lag, "in"), "Lag reads Wave")
        check(cp.connect(S.lag, S.math_node, "in"), "Math reads Lag")
        check(output.connectInput(0, S.math_node), "Output reads Math")
        S.lag.getParam("lag").set(LAG, LAG)
        S.math_node.getParam("multiply").setValue(MULTIPLY)
        S.math_node.getParam("postAdd").setValue(POST_ADD)

        S.layer_waves = tuple(sgu.create(app, "curve_Wave", 300 + 150 * i, -300, S.network)
                              for i in range(len(LAYER_AMPLITUDES)))
        for node, amplitude in zip(S.layer_waves, LAYER_AMPLITUDES):
            node.getParam("amplitude").setValue(amplitude)
        S.layer_mix = sgu.create(app, "curve_LayerMix", 450, -100, S.network)
        S.layer_mix.getParam("layerCount").setValue(len(LAYER_WEIGHTS))
        yield ("sleep", SETTLE_MS)
        for i, weight in enumerate(LAYER_WEIGHTS):
            knob = S.layer_mix.getParam("layer%dWeight" % (i + 1))
            require(knob is not None, "Layer Mix has a weight for layer %d" % (i + 1))
            knob.setValue(weight)
        check(cp.connect(S.layer_waves[0], S.layer_mix, "in"), "Layer Mix's in reads the base wave")
        check(cp.connect(S.layer_waves[1], S.layer_mix, "in1"), "Layer Mix's in1 reads the first layer")
        ports = list(S.layer_mix.getPorts())
        check("in" in ports and "in1" in ports and REVEALED not in ports,
              "Layer Mix shows in and in1, and %s is hidden (%r)" % (REVEALED, ports))

        gt.section("show port")
        ok = yield from sgu.focus_graph(graph)
        require(ok, "the network's graph is active")
        name = pg.full_name(S.network, S.layer_mix)
        pg.frame(graph, S.layer_mix)
        yield ("sleep", SETTLE_MS)
        body = pg.items(graph, "body", name, visible_only=False)
        require(bool(body), "Layer Mix has a body item")
        found = yield from pg.context_menu_choose(graph, pg.view_point(graph, body[0]), "showPort", "showPort_" + REVEALED)
        check(found, "Layer Mix's context menu lists %s under Show Port" % REVEALED)
        ok = yield ("until", lambda: REVEALED in list(S.layer_mix.getPorts()), cp.WAIT_S)
        check(ok, "Show Port reveals %s (%r)" % (REVEALED, list(S.layer_mix.getPorts())))
        ok = yield ("until", lambda: REVEALED in pg.names(graph, "input", name), cp.WAIT_S)
        check(ok, "the graph draws the %s port (%r)" % (REVEALED, pg.names(graph, "input", name)))
        check(cp.connect(S.layer_waves[2], S.layer_mix, REVEALED), "Layer Mix's %s reads the second layer" % REVEALED)

        yield ("sleep", SETTLE_MS)
        check(not gt.node_error(S.lag), "Lag has no error (%r)" % gt.node_error(S.lag))
        check(not gt.node_error(S.math_node), "Math has no error (%r)" % gt.node_error(S.math_node))
        check(not gt.node_error(S.layer_mix), "Layer Mix has no error (%r)" % gt.node_error(S.layer_mix))
        graph.centerOn(225, -150)
        yield ("sleep", SETTLE_MS)
        cp.check_fits("network")
        gt.shot("curve_operators_network.png")
        yield from check_title_icons(graph)

    def dot_rect(port):
        # The port's bounding rect also covers its hit area and halo, which reach into the title bar.
        radius = port.data(10)
        centre = port.scenePos()
        return QRectF(centre.x() - radius, centre.y() - radius, 2 * radius, 2 * radius)

    def check_title_icons(graph):
        gt.section("title icons")
        drawn = 0
        for node, label in ((S.wave, "Wave"), (S.lag, "Lag"), (S.math_node, "Math"), (S.layer_mix, "Layer Mix")):
            name = pg.full_name(S.network, node)
            titles = pg.items(graph, "title", name)
            require(bool(titles), "%s has a title item" % label)
            title = titles[0].sceneBoundingRect()
            ports = pg.items(graph, "input", name) + pg.items(graph, "output", name)
            for icon in pg.items(graph, "icon", name):
                drawn += 1
                rect = icon.sceneBoundingRect()
                check(rect.top() >= title.top() - ICON_TOLERANCE and rect.bottom() <= title.bottom() + ICON_TOLERANCE,
                      "%s's icon %r lies within the title bar %r" % (label, rect, title))
                check(rect.right() <= title.left() + ICON_TOLERANCE,
                      "%s's icon %r is left of the name %r" % (label, rect, title))
                hit = [port.data(1) for port in ports if dot_rect(port).intersects(rect)]
                check(not hit, "%s's icon overlaps no port (%r)" % (label, hit))
        check(drawn > 0, "the operators draw their icons in the title bar")
        pg.frame(graph, S.math_node)
        yield ("sleep", SETTLE_MS)
        gt.shot("curve_operators_title_icons.png")

    def check_plot(node, label, value_at):
        ok, control, missed = yield from cp.show(node, "wave", value_at, FIRST, LAST)
        check(ok, "%s's wave is drawn at the expected values (missed %r)" % (label, missed))
        check(control, "the check of %s tells a shifted plot apart" % label)

    def state_curves():
        gt.section("curves")
        check(cp.open_panel(app, S.network, S.lag), "opened Lag's panel")
        check(cp.open_panel(app, S.network, S.math_node, only=False), "opened Math's panel")
        check(cp.open_panel(app, S.network, S.layer_mix, only=False), "opened Layer Mix's panel")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        for node, label in ((S.lag, "Lag"), (S.math_node, "Math"), (S.layer_mix, "Layer Mix")):
            check(view(node), "the network views %s" % label)
            ok = yield ("until", lambda: curve_rows(node) == ["wave"], cp.WAIT_S)
            check(ok, "%s shows one curve row, wave (%r)" % (label, curve_rows(node)))
        lag_values = lagged(wave())
        yield from check_plot(S.lag, "Lag", lag_values)
        yield from check_plot(S.math_node, "Math", mathed(lag_values))
        yield from check_plot(S.layer_mix, "Layer Mix", layer_mixed())
        report("NOTE Lag at frame %d: %r, Math: %r, Layer Mix: %r"
               % (FIRST + 6, lag_values(FIRST + 6), mathed(lag_values)(FIRST + 6), layer_mixed()(FIRST + 6)))

    def state_layer_mix_panel():
        gt.section("layer mix panel")
        check(cp.open_panel(app, S.network, S.layer_mix), "opened Layer Mix's panel")
        ok = yield ("until", lambda: bool(cp.visible_panels()), cp.WAIT_S)
        require(ok, "the properties panel is showing")
        yield ("sleep", SETTLE_MS)
        labels = set()
        for panel in cp.visible_panels():
            labels |= set(w.text().strip().rstrip(":") for w in panel.findChildren(QLabel) if w.isVisible())
        for label in LAYER_LABELS:
            check(label in labels, "the Layer Mix panel shows %s" % label)
        cp.check_fits("layer mix panel")
        gt.shot("curve_operators_layer_mix_panel.png")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("network", state_network), ("curves", state_curves),
                            ("layer mix panel", state_layer_mix_panel)):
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
