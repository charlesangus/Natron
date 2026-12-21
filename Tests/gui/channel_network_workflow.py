"""A channel network, used end to end at 1920x1080.

Builds Wave -> Noise -> Output inside a Channel Network and walks one session through it, one state
at a time, a screenshot per state: the network's graph; the curves of Wave and Noise against the
wave's own formula; knob edits redrawing the plots; a Fetch Knob of an animated Transform against
the Transform's own values at ten integer frames; an expression cycle refused with an error naming
the fetched knob, and the error clearing once the expression is gone; a project range change
adding samples; the properties panel; and a save and reload that restores the network, its
content hashes and its plots.

A plot is read off the pixels of the curve editor, so values agree to a few pixels, not exactly.
Every expected value comes from the wave formula or from the source knob's getValueAtTime.

Usage: Tests/gui/run-gui-test.sh Tests/gui/channel_network_workflow.py <Natron binary>
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WAIT_S = 20.0
LOAD_TIMEOUT_S = 60.0
WATCHDOG_S = 600
FPS = 24.0
FIRST, LAST = 1, 25
LONG_LAST = 40
FRAMES = (3, 5, 7, 9, 11, 14, 16, 19, 21, 23)
NEW_FRAMES = (28, 31, 34, 37, 39)
TOLERANCE_PX = 3
HUE_TOLERANCE = 12
SCREEN_W, SCREEN_H = 1920, 1080
FETCHED = (("translate_x", "translate", 0), ("translate_y", "translate", 1), ("rotate", "rotate", 0),
           ("scale_x", "scale", 0), ("scale_y", "scale", 1))
KEYS = {
    ("translate", 0): ((1, 0.0), (8, 120.0), (17, -80.0), (25, 40.0)),
    ("translate", 1): ((1, 30.0), (12, -60.0), (25, 90.0)),
    ("rotate", 0): ((1, 0.0), (10, 45.0), (20, -30.0), (25, 10.0)),
    ("scale", 0): ((1, 1.0), (13, 2.5), (25, 0.6)),
    ("scale", 1): ((1, 0.8), (9, 1.7), (25, 1.2)),
}
PROJECT_PATH = None

try:
    import math

    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QRect, Qt, Q_ARG
    from PySide6.QtGui import QColor, QGuiApplication, QKeyEvent
    from PySide6.QtWidgets import QApplication, QLabel, QTreeWidget, QWidget

    import guitest as gt
    import shader_graph_util as sgu
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    PROJECT_PATH = os.path.join(gt.OUT, "channel_network_workflow.ntpz")

    _editor_keepalive = []
    _node_keepalive = []

    def make_curve_editor_current():
        editors = gt.widgets_of("CurveEditor")
        pane = editors[0] if editors else None
        while pane is not None and gt.class_name(pane) != "TabWidget":
            pane = pane.parentWidget()
        if pane is None:
            return False
        for bar in pane.findChildren(QWidget):
            if gt.class_name(bar) != "TabBar":
                continue
            for i in range(bar.count()):
                if "curve" in bar.tabText(i).lower():
                    QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                    QApplication.processEvents()
                    return True
        return False

    def editor_tree():
        """Found again on every call: a child wrapper dies with its parent's, so the editor's is held."""
        editors = gt.widgets_of("CurveEditor")
        trees = editors[0].findChildren(QTreeWidget) if editors else []
        if trees:
            _editor_keepalive[:] = [editors[0]]
        return trees[0] if trees else None

    def channels_item(node):
        tree = editor_tree()
        if tree is None:
            return None
        label = node.getLabel()
        for i in range(tree.topLevelItemCount()):
            top = tree.topLevelItem(i)
            if top.text(0) != label:
                continue
            for j in range(top.childCount()):
                if top.child(j).text(0).startswith("Channels"):
                    return top.child(j)
        return None

    def channel_rows(node):
        item = channels_item(node)
        if item is None:
            return None
        return [item.child(i).text(0) for i in range(item.childCount())]

    def channels_text(node):
        item = channels_item(node)
        return item.text(0) if item is not None else ""

    def select_row(node, name):
        tree = editor_tree()
        item = channels_item(node)
        if tree is None or item is None:
            return False
        for i in range(item.childCount()):
            if item.child(i).text(0) == name:
                tree.expandItem(item)
                tree.clearSelection()
                tree.setCurrentItem(item.child(i))
                item.child(i).setSelected(True)
                QApplication.processEvents()
                return item.child(i).isSelected()
        return False

    def curve_widget():
        editors = gt.widgets_of("CurveEditor")
        found = [w for w in editors[0].findChildren(QWidget) if gt.class_name(w) == "CurveWidget"] if editors else []
        if found:
            _editor_keepalive[:] = [editors[0]]
        return found[0] if found else None

    def grab_plot():
        widget = curve_widget()
        QApplication.processEvents()
        if widget is None:
            return QGuiApplication.primaryScreen().grabWindow(0, 0, 0, 1, 1).toImage()
        origin = widget.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(
            0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()

    def press_frame_selected():
        widget = curve_widget()
        if widget is None:
            return
        widget.setFocus()
        for kind in (QEvent.KeyPress, QEvent.KeyRelease):
            QApplication.sendEvent(widget, QKeyEvent(kind, Qt.Key_F, Qt.NoModifier))
        QApplication.processEvents()

    class View:
        """What framing a plot with these bounds shows."""

        def __init__(self, first, last, low, high):
            self.left = first - 0.1 * (last - first)
            self.right = last + 0.11 * (last - first)
            self.bottom = low - 0.1 * (high - low)
            self.top = high + 0.11 * (high - low)

        def pixel(self, image, frame, value):
            x = (frame - self.left) / (self.right - self.left) * image.width()
            y = (self.top - value) / (self.top - self.bottom) * image.height()
            return x, y

    def sample_view(value_at, first, last):
        values = [value_at(f) for f in range(first, last + 1)]
        return View(first, last, min(values), max(values))

    def hue_at(image, x, y):
        if not (0 <= x < image.width() and 0 <= y < image.height()):
            return None
        colour = QColor(image.pixel(int(x), int(y)))
        if colour.saturation() < 90 or colour.value() < 45:
            return None
        return colour.hue()

    def same_hue(a, b):
        return a is not None and abs((a - b + 180) % 360 - 180) <= HUE_TOLERANCE

    def plot_hue(image):
        """The hue found in the most columns: a plot spans the image, a marker only a few columns."""
        columns = {}
        for x in range(0, image.width(), 4):
            seen = set()
            for y in range(image.height()):
                hue = hue_at(image, x, y)
                if hue is not None:
                    seen.add(hue // 10)
            for bucket in seen:
                columns[bucket] = columns.get(bucket, 0) + 1
        if not columns:
            return None
        best = max(columns, key=columns.get)
        return best * 10 + 5 if columns[best] >= image.width() / 4 / 3 else None

    def misses(image, view, hue, value_at, frames=FRAMES):
        if hue is None:
            return list(frames)
        missed = []
        for frame in frames:
            x, y = view.pixel(image, frame, value_at(frame))
            if not any(same_hue(hue_at(image, round(x) + dx, round(y) + dy), hue)
                       for dx in (-1, 0, 1) for dy in range(-TOLERANCE_PX, TOLERANCE_PX + 1)):
                missed.append(frame)
        return missed

    def draws(view, value_at, frames=FRAMES):
        image = grab_plot()
        return not misses(image, view, plot_hue(image), value_at, frames)

    def trace(image, hue, view, frames=FRAMES):
        """The mean row of the plot's pixels at each frame's column, None where there are none."""
        found = []
        for frame in frames:
            x = round(view.pixel(image, frame, 0.0)[0])
            ys = [y for y in range(image.height()) if same_hue(hue_at(image, x, y), hue)]
            found.append(sum(ys) / len(ys) if ys else None)
        return found

    def traces_differ(a, b, at_least=3):
        return sum(1 for p, q in zip(a, b) if p is None or q is None or abs(p - q) > TOLERANCE_PX) >= at_least

    def wave(amplitude=1.0, period=1.0, phase=0.0):
        """The Wave node's sine, bias, offset, decay and ramp at their defaults: period in seconds."""
        return lambda frame: amplitude * math.sin(2.0 * math.pi * (frame / FPS / period + phase))

    def show(node, row, value_at, first, last, frames=FRAMES):
        """Frames row's plot and waits for it to be drawn at value_at at each of frames. Returns
        (drawn, view, the control: a plot shifted by a tenth of the height is told apart)."""
        selected = select_row(node, row)
        view = sample_view(value_at, first, last)

        def framed():
            press_frame_selected()
            return draws(view, value_at, frames)

        ok = yield ("until", framed, WAIT_S)
        image = grab_plot()
        hue = plot_hue(image)
        shift = 0.1 * (view.top - view.bottom)
        control = bool(misses(image, view, hue, lambda f: value_at(f) + shift, frames))
        missed = misses(image, view, hue, value_at, frames)
        return selected and ok, view, control, missed

    def graph_view(group):
        if group is not None:
            return sgu.graph_of(group)
        found = [w for w in gt.widgets_of("NodeGraph") if not w.objectName()]
        return found[0] if found else None

    def open_panel(group, node, only=True):
        graph = graph_view(group)
        if graph is None:
            return False
        if only:
            gt.close_all_panels()
        app.selectNode(node, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()
        return True

    def visible_panels():
        found = []
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if panel.isVisible():
                    found.append(panel)
            except RuntimeError:
                continue
        return found

    def fit_problems():
        """What of the main window and the open panels does not fit a 1920x1080 screen at scale 1."""
        screen = QRect(0, 0, SCREEN_W, SCREEN_H)
        problems = []
        if QGuiApplication.primaryScreen().devicePixelRatio() != 1.0:
            problems.append("device pixel ratio %r" % QGuiApplication.primaryScreen().devicePixelRatio())
        widgets = [("main window", sgu.main_window())] + [("panel", p) for p in visible_panels()]
        for name, widget in widgets:
            if widget is None:
                problems.append(name + " not found")
                continue
            rect = QRect(widget.mapToGlobal(QPoint(0, 0)), widget.size())
            if not screen.contains(rect):
                problems.append("%s at %d,%d %dx%d" % (name, rect.x(), rect.y(), rect.width(), rect.height()))
            hint = widget.minimumSizeHint()
            if hint.width() > SCREEN_W or hint.height() > SCREEN_H:
                problems.append("%s needs at least %dx%d" % (name, hint.width(), hint.height()))
        return problems

    def check_fits(state):
        problems = fit_problems()
        check(not problems, "%s: the window and the panels fit 1920x1080 at scale 1 (%s)" % (state, "; ".join(problems)))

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
        """The nodes the states share. Wrappers die with the project, so reload rebuilds them."""
        network = None
        wave = None
        noise = None
        output = None
        fetch = None
        transform = None
        amplitude = 1.0
        period = 1.0
        net_name = ""
        transform_name = ""

    S = Session()

    def fetched_value(name, dimension):
        return lambda frame: S.transform.getParam(name).getValueAtTime(frame, dimension)

    def check_fetch_rows(state, first, last):
        """Every fetched channel is drawn at the Transform's own value at ten integer frames."""
        for row, name, dimension in FETCHED:
            source = fetched_value(name, dimension)
            ok, _view, control, missed = yield from show(S.fetch, row, source, first, last)
            check(ok, "%s: %s is drawn at Transform %s[%d].getValueAtTime (missed %r)" % (state, row, name, dimension, missed))
            check(control, "%s: the check for %s tells a shifted plot apart" % (state, row))

    def state_graph():
        gt.section("graph")
        S.network = sgu.create(app, "ChannelNetwork", 0, 0)
        S.net_name = S.network.getScriptName()
        gt.require(sgu.open_graph(app, S.network), "opened the network's graph")
        S.wave = sgu.create(app, "channel_Wave", 0, -200, S.network)
        S.noise = sgu.create(app, "channel_Noise", 0, -100, S.network)
        outputs = children_of(S.network, "channel_Output")
        gt.require(len(outputs) == 1, "the network has an Output")
        S.output = outputs[0]
        check(S.noise.connectInput(0, S.wave), "connected Wave to Noise")
        check(S.output.connectInput(0, S.noise), "connected Noise to Output")
        wired = S.noise.getInput(0)
        check(wired is not None and wired.getScriptName() == S.wave.getScriptName(), "Noise reads Wave")
        wired = S.output.getInput(0)
        check(wired is not None and wired.getScriptName() == S.noise.getScriptName(), "Output reads Noise")
        graph = graph_view(S.network)
        check(graph is not None and graph.isVisible(), "the network's graph is showing")
        yield ("sleep", 300)
        check_fits("graph")
        gt.shot("channel_network_workflow_graph.png")

    def state_curves():
        gt.section("curves")
        check(open_panel(S.network, S.wave), "opened Wave's panel")
        check(open_panel(S.network, S.noise, only=False), "opened Noise's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        ok = yield ("until", lambda: channel_rows(S.wave) == ["wave"], WAIT_S)
        check(ok, "Wave shows one channel row (%r)" % (channel_rows(S.wave),))
        ok = yield ("until", lambda: sorted(channel_rows(S.noise) or []) == ["noise", "wave"], WAIT_S)
        check(ok, "Noise shows its own channel and the wave it passes on (%r)" % (channel_rows(S.noise),))

        ok, _view, control, missed = yield from show(S.wave, "wave", wave(), FIRST, LAST)
        check(ok, "Wave's plot follows A*sin(2*pi*(frame/fps/period+phase)) (missed %r)" % (missed,))
        check(control, "the check tells a shifted plot apart")
        ok, _view, _control, missed = yield from show(S.noise, "wave", wave(), FIRST, LAST)
        check(ok, "Noise passes the wave on unchanged (missed %r)" % (missed,))
        check(select_row(S.noise, "noise"), "selected the noise's row")
        press_frame_selected()
        ok = yield ("until", lambda: plot_hue(grab_plot()) is not None, WAIT_S)
        check(ok, "the noise is drawn")
        ok, _view, _control, _missed = yield from show(S.wave, "wave", wave(), FIRST, LAST)
        check_fits("curves")
        gt.shot("channel_network_workflow_curves.png")

    def state_edits():
        gt.section("edits")
        unit = View(FIRST, LAST, -1.0, 1.0)
        check(select_row(S.wave, "wave"), "selected the wave's row")
        press_frame_selected()
        ok = yield ("until", lambda: draws(unit, wave()), WAIT_S)
        check(ok, "the plot is in the unit view before the edits")

        S.amplitude = 0.5
        S.wave.getParam("amplitude").setValue(S.amplitude)
        ok = yield ("until", lambda: draws(unit, wave(S.amplitude)), WAIT_S)
        check(ok, "an amplitude edit redraws the plot at the new amplitude")
        check(bool(misses(grab_plot(), unit, plot_hue(grab_plot()), wave(1.0))), "the old amplitude is no longer drawn")

        S.period = 0.5
        S.wave.getParam("period").setValue(S.period)
        ok = yield ("until", lambda: draws(unit, wave(S.amplitude, S.period)), WAIT_S)
        check(ok, "a period edit redraws the plot at the new period")

        check(select_row(S.noise, "wave"), "selected the wave's row under Noise")
        ok = yield ("until", lambda: draws(unit, wave(S.amplitude, S.period)), WAIT_S)
        check(ok, "Noise's copy of the wave follows the edit of the node above it")

        check(select_row(S.noise, "noise"), "selected the noise's row")
        press_frame_selected()
        ok = yield ("until", lambda: plot_hue(grab_plot()) is not None, WAIT_S)
        gt.require(ok, "the noise is drawn")
        view = View(FIRST, LAST, -1.0, 1.0)
        first_image = grab_plot()
        hue = plot_hue(first_image)
        before = trace(first_image, hue, view)
        S.noise.getParam("seed").setValue(S.noise.getParam("seed").getValue() + 1)
        ok = yield ("until", lambda: traces_differ(before, trace(grab_plot(), hue, view)), WAIT_S)
        check(ok, "a seed edit changes the noise's samples")
        S.noise.getParam("seed").setValue(S.noise.getParam("seed").getValue() - 1)
        ok = yield ("until", lambda: not traces_differ(before, trace(grab_plot(), hue, view), 1), WAIT_S)
        check(ok, "the first seed gives the first noise back")

        check(select_row(S.wave, "wave"), "selected the wave's row")
        press_frame_selected()
        ok = yield ("until", lambda: draws(unit, wave(S.amplitude, S.period)), WAIT_S)
        check(ok, "the wave is still drawn after the noise edits")
        check_fits("edits")
        gt.shot("channel_network_workflow_edits.png")

    def state_fetch():
        gt.section("fetch")
        S.transform = sgu.create(app, "Transform", 400, 0)
        S.transform_name = S.transform.getScriptName()
        for (name, dimension), keys in KEYS.items():
            for frame, value in keys:
                S.transform.getParam(name).setValueAtTime(value, frame, dimension)
        for (name, dimension), keys in KEYS.items():
            check(S.transform.getParam(name).getNumKeys(dimension) == len(keys),
                  "Transform %s[%d] has its %d keys" % (name, dimension, len(keys)))
        S.fetch = sgu.create(app, "channel_Fetch", 300, -100, S.network)
        paths = " ".join("%s.%s" % (S.transform_name, name) for name in ("translate", "rotate", "scale"))
        S.fetch.getParam("knobs").setValue(paths)
        check(open_panel(S.network, S.fetch), "opened Fetch Knob's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        names = sorted(row for row, _n, _d in FETCHED)
        ok = yield ("until", lambda: sorted(channel_rows(S.fetch) or []) == names, WAIT_S)
        check(ok, "Fetch Knob shows a row per fetched dimension (%r)" % (channel_rows(S.fetch),))
        check(not gt.node_error(S.fetch), "Fetch Knob has no error (%r)" % gt.node_error(S.fetch))
        yield from check_fetch_rows("fetch", FIRST, LAST)

        # The new key stays inside the framed view, so the plot is compared in the same view.
        rotate = S.transform.getParam("rotate")
        check(select_row(S.fetch, "rotate"), "selected the rotate row")
        press_frame_selected()
        view = sample_view(fetched_value("rotate", 0), FIRST, LAST)
        rotate.setValueAtTime(10.0, 10, 0)
        ok = yield ("until", lambda: draws(view, fetched_value("rotate", 0)), WAIT_S)
        check(ok, "moving a key of Transform's rotate redraws the fetched plot at its new values")
        check_fits("fetch")
        gt.shot("channel_network_workflow_fetch.png")

    def state_cycle():
        gt.section("cycle")
        check(open_panel(S.network, S.fetch), "opened Fetch Knob's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        ok = yield ("until", lambda: len(channel_rows(S.fetch) or []) == len(FETCHED), WAIT_S)
        check(ok, "Fetch Knob shows its rows before the cycle")
        rotate = S.transform.getParam("rotate")
        expression = "len(root.%s.%s.knobs.get())" % (S.net_name, S.fetch.getScriptName())
        made = rotate.setExpression(expression, False, 0)
        check(made, "put an expression on Transform's rotate that reads the Fetch (%s)" % expression)
        fetched = "%s.rotate" % S.transform_name
        ok = yield ("until", lambda: "forms a cycle" in gt.node_error(S.fetch), WAIT_S)
        check(ok, "Fetch Knob reports a cycle (%r)" % gt.node_error(S.fetch))
        check(fetched in gt.node_error(S.fetch), "the error names %s (%r)" % (fetched, gt.node_error(S.fetch)))
        check("forms a cycle" in channels_text(S.fetch) and fetched in channels_text(S.fetch),
              "the Channels row says what is wrong (%r)" % channels_text(S.fetch))
        check_fits("cycle")
        gt.shot("channel_network_workflow_cycle.png")

        rotate.setExpression("", False, 0)
        ok = yield ("until", lambda: not gt.node_error(S.fetch), WAIT_S)
        check(ok, "the error clears once the expression is removed (%r)" % gt.node_error(S.fetch))
        ok = yield ("until", lambda: not channels_text(S.fetch).count("cycle"), WAIT_S)
        check(ok, "the Channels row clears with it (%r)" % channels_text(S.fetch))
        ok = yield ("until", lambda: len(channel_rows(S.fetch) or []) == len(FETCHED), WAIT_S)
        check(ok, "every row is back (%r)" % (channel_rows(S.fetch),))
        ok, _view, _control, missed = yield from show(S.fetch, "rotate", fetched_value("rotate", 0), FIRST, LAST)
        check(ok, "rotate is drawn at the Transform's values again (missed %r)" % (missed,))
        gt.shot("channel_network_workflow_cycle_cleared.png")

    def state_range():
        gt.section("range")
        check(open_panel(S.network, S.wave), "opened Wave's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        value_at = wave(S.amplitude, S.period)
        new_view = sample_view(value_at, FIRST, LONG_LAST)
        ok, _view, _control, missed = yield from show(S.wave, "wave", value_at, FIRST, LAST)
        check(ok, "the wave is drawn over the first range (missed %r)" % (missed,))
        image = grab_plot()
        check(bool(misses(image, new_view, plot_hue(image), value_at, NEW_FRAMES)),
              "the new frames are not drawn at the wave's values before the change")
        hash_before = S.wave.getContentHash()

        app.getProjectParam("frameRange").set(FIRST, LONG_LAST)
        ok = yield ("until", lambda: S.wave.getContentHash() != hash_before, WAIT_S)
        check(ok, "the range change moves Wave's content hash")
        check(app.getProjectParam("frameRange").getValue(1) == LONG_LAST, "the project range ends at %d" % LONG_LAST)

        def reframed():
            press_frame_selected()
            return draws(new_view, value_at, NEW_FRAMES + FRAMES)

        ok = yield ("until", reframed, WAIT_S)
        image = grab_plot()
        check(ok, "the wave is drawn over the new range at its own values (missed %r)" %
              (misses(image, new_view, plot_hue(image), value_at, NEW_FRAMES + FRAMES),))
        check_fits("range")
        gt.shot("channel_network_workflow_range.png")

    def state_panel():
        gt.section("panel")
        check(open_panel(S.network, S.wave), "opened Wave's panel")
        ok = yield ("until", lambda: bool(visible_panels()), WAIT_S)
        check(ok, "the properties panel is showing")
        labels = []
        for panel in visible_panels():
            labels += [w.text().lower() for w in panel.findChildren(QLabel)]
        check(any("amplitude" in text for text in labels), "the panel shows the Amplitude knob")
        check(any("period" in text for text in labels), "the panel shows the Period knob")
        check_fits("panel")
        gt.shot("channel_network_workflow_panel.png")

    def hashes():
        found = {}
        for node in (S.network, S.wave, S.noise, S.output, S.fetch):
            found[node.getScriptName()] = node.getContentHash()
        return found

    def state_reload():
        gt.section("reload")
        hashes_before = hashes()
        report("NOTE content hashes before saving: %r" % (hashes_before,))
        check(all(h != 0 for h in hashes_before.values()), "every node has a content hash")
        gt.require(app.saveProjectAs(PROJECT_PATH), "saved the project to " + PROJECT_PATH)
        gt.close_all_panels()
        gt.require(app.resetProject(), "reset the project")
        yield ("sleep", 500)
        gt.require(app.loadProject(PROJECT_PATH) is not None, "reopened " + PROJECT_PATH)
        ok = yield ("until", lambda: app.getNode(S.net_name) is not None, LOAD_TIMEOUT_S)
        gt.require(ok, "the network is back after reopening")
        yield ("sleep", 500)

        S.network = app.getNode(S.net_name)
        gt.require(sgu.open_graph(app, S.network), "opened the network's graph again")
        S.wave = children_of(S.network, "channel_Wave")[0]
        S.noise = children_of(S.network, "channel_Noise")[0]
        S.output = children_of(S.network, "channel_Output")[0]
        S.fetch = children_of(S.network, "channel_Fetch")[0]
        S.transform = app.getNode(S.transform_name)
        gt.require(S.transform is not None, "the Transform is back")
        check(sorted(n.getScriptName() for n in (S.wave, S.noise, S.output, S.fetch)) == sorted(
              n for n in hashes_before if n != S.net_name), "the network holds the nodes it was saved with")
        wired = S.noise.getInput(0)
        check(wired is not None and wired.getScriptName() == S.wave.getScriptName(), "Noise still reads Wave")
        wired = S.output.getInput(0)
        check(wired is not None and wired.getScriptName() == S.noise.getScriptName(), "Output still reads Noise")
        check(S.wave.getParam("amplitude").getValue() == S.amplitude and S.wave.getParam("period").getValue() == S.period,
              "Wave's knobs are as saved")
        check(app.getProjectParam("frameRange").getValue(1) == LONG_LAST, "the project range is as saved")

        hashes_after = hashes()
        check(hashes_after == hashes_before, "the content hashes are the same after reload (%r, was %r)" %
              (hashes_after, hashes_before))

        check(open_panel(S.network, S.wave), "opened Wave's panel")
        check(open_panel(S.network, S.noise, only=False), "opened Noise's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        ok = yield ("until", lambda: channel_rows(S.wave) == ["wave"], WAIT_S)
        check(ok, "Wave shows its channel after reload (%r)" % (channel_rows(S.wave),))
        ok = yield ("until", lambda: sorted(channel_rows(S.noise) or []) == ["noise", "wave"], WAIT_S)
        check(ok, "Noise shows its channels after reload (%r)" % (channel_rows(S.noise),))
        value_at = wave(S.amplitude, S.period)
        ok, _view, _control, missed = yield from show(S.wave, "wave", value_at, FIRST, LONG_LAST, NEW_FRAMES + FRAMES)
        check(ok, "the wave is drawn at its own values over the saved range (missed %r)" % (missed,))
        check(open_panel(S.network, S.fetch), "opened Fetch Knob's panel")
        check(make_curve_editor_current(), "brought the curve editor to the front")
        names = sorted(row for row, _n, _d in FETCHED)
        ok = yield ("until", lambda: sorted(channel_rows(S.fetch) or []) == names, WAIT_S)
        check(ok, "Fetch Knob shows its rows after reload (%r)" % (channel_rows(S.fetch),))
        yield from check_fetch_rows("reload", FIRST, LONG_LAST)
        check_fits("reload")
        gt.shot("channel_network_workflow_reloaded.png")

    def steps():
        ok = yield ("until", lambda: sgu.root_graph() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the node graph is up")
        win = sgu.main_window()
        gt.require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        gt.require(ok, "the main window is active")
        gt.close_all_panels()
        sgu.park_viewer(app)
        app.getProjectParam("frameRate").setValue(FPS)
        app.getProjectParam("frameRange").set(FIRST, LAST)

        for name, state in (("graph", state_graph), ("curves", state_curves), ("edits", state_edits),
                            ("fetch", state_fetch), ("cycle", state_cycle), ("range", state_range),
                            ("panel", state_panel), ("reload", state_reload)):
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
