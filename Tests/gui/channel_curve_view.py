"""The curve editor shows what a channel node makes.

Builds Wave -> Noise -> Output inside a Channel Network and checks, on the pixels of the curve
editor: the rows of a node's channels, the drawn values against the wave's own formula at ten
frames, a knob edit redrawing the plot in place with no viewer connected, a rename keeping the
selected row, the network showing its Output's channels, an error keeping the last plot, dragging
over a plot changing nothing, a spike of one sample in 100000, and the closed panel letting go of
the node.

Usage: Tests/gui/run-gui-test.sh Tests/gui/channel_curve_view.py <Natron binary>
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WAIT_S = 20.0
WATCHDOG_S = 400
FPS = 24.0
FIRST, LAST = 1.0, 25.0
FRAMES = (3, 5, 7, 9, 11, 14, 16, 19, 21, 23)
TOLERANCE_PX = 3
HUE_TOLERANCE = 12
SPIKE_SAMPLES = 100000

try:
    import math

    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt, Q_ARG
    from PySide6.QtGui import QColor, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QTreeWidget, QWidget

    import guitest as gt
    import shader_graph_util as sgu
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _editor_keepalive = []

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
        """The curve editor's tree, found again on every call: a wrapper held across a yield is
        marked deleted, and a child wrapper dies with its parent's."""
        editors = gt.widgets_of("CurveEditor")
        trees = editors[0].findChildren(QTreeWidget) if editors else []
        if trees:
            _editor_keepalive[:] = [editors[0]]
        return trees[0] if trees else None

    def channels_item(node):
        """The Channels row under the node's row, None when there is none."""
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

    def is_row_selected(node, name):
        item = channels_item(node)
        if item is None:
            return False
        return any(item.child(i).text(0) == name and item.child(i).isSelected() for i in range(item.childCount()))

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
        """The curve editor's plot: other panes have curve widgets of their own."""
        editors = gt.widgets_of("CurveEditor")
        found = [w for w in editors[0].findChildren(QWidget) if gt.class_name(w) == "CurveWidget"] if editors else []
        if found:
            _editor_keepalive[:] = [editors[0]]
        return found[0] if found else None

    def grab_plot():
        widget = curve_widget()
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(
            0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()

    def press_frame_selected():
        """Frames the selected curves, as the F key does."""
        widget = curve_widget()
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

    def hue_at(image, x, y):
        """The hue of a coloured pixel, None for a grey one or one outside the image."""
        if not (0 <= x < image.width() and 0 <= y < image.height()):
            return None
        colour = QColor(image.pixel(int(x), int(y)))
        if colour.saturation() < 90 or colour.value() < 45:
            return None
        return colour.hue()

    def same_hue(a, b):
        return a is not None and abs((a - b + 180) % 360 - 180) <= HUE_TOLERANCE

    def plot_hue(image):
        """The hue found in the most columns. A plot spans the image, a marker only a few columns."""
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
        """The frames at which the plot is not drawn at value_at(frame)."""
        if hue is None:
            return list(frames)
        missed = []
        for frame in frames:
            x, y = view.pixel(image, frame, value_at(frame))
            if not any(same_hue(hue_at(image, round(x) + dx, round(y) + dy), hue)
                       for dx in (-1, 0, 1) for dy in range(-TOLERANCE_PX, TOLERANCE_PX + 1)):
                missed.append(frame)
        return missed

    def sine(amplitude):
        return lambda frame: amplitude * math.sin(2.0 * math.pi * frame / FPS)

    def draws(view, value_at, frames=FRAMES):
        image = grab_plot()
        return not misses(image, view, plot_hue(image), value_at, frames)

    def brightness(image, view, value_at):
        """How bright the plot is drawn: the median over the frames of the brightest pixel there."""
        found = []
        for frame in FRAMES:
            x, y = view.pixel(image, frame, value_at(frame))
            found.append(max(QColor(image.pixel(round(x) + dx, round(y) + dy)).value()
                             for dx in (-1, 0, 1) for dy in range(-TOLERANCE_PX, TOLERANCE_PX + 1)))
        return sorted(found)[len(found) // 2]

    def drag_over_plot(view, start, end):
        """Drags with the left button between two (frame, value) points."""
        widget = curve_widget()
        size = grab_plot()
        first = QPointF(*view.pixel(size, *start))
        last = QPointF(*view.pixel(size, *end))
        steps_count = 8

        def send(kind, pos, button, buttons):
            QApplication.sendEvent(widget, QMouseEvent(kind, pos, QPointF(widget.mapToGlobal(pos.toPoint())),
                                                       button, buttons, Qt.NoModifier))

        send(QEvent.MouseMove, first, Qt.NoButton, Qt.NoButton)
        send(QEvent.MouseButtonPress, first, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps_count + 1):
            send(QEvent.MouseMove, first + (last - first) * (i / steps_count), Qt.NoButton, Qt.LeftButton)
        send(QEvent.MouseButtonRelease, last, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def graph_view(group):
        """The group's graph, the main one for None, whether or not its tab is current."""
        if group is not None:
            return sgu.graph_of(group)
        found = [w for w in gt.widgets_of("NodeGraph") if not w.objectName()]
        return found[0] if found else None

    def open_panel(group, node, only=True):
        graph = graph_view(group)
        gt.require(graph is not None, "found the graph of " + node.getLabel())
        if only:
            gt.close_all_panels()
        app.selectNode(node, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def set_range(node, first, last):
        node.getParam("channelRange").set("custom")
        node.getParam("start").setValue(first)
        node.getParam("end").setValue(last)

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

        network = sgu.create(app, "ChannelNetwork", 0, 0)
        gt.require(sgu.open_graph(app, network), "opened the network's graph")
        wave = sgu.create(app, "channel_Wave", 0, -200, network)
        noise = sgu.create(app, "channel_Noise", 0, -100, network)
        lone = sgu.create(app, "channel_Wave", 300, -200, network)
        outputs = [n for n in network.getChildren() if n.getPluginID() == "channel_Output"]
        gt.require(len(outputs) == 1, "the network has an Output")
        gt.require(noise.connectInput(0, wave), "connected Wave to Noise")
        gt.require(outputs[0].connectInput(0, noise), "connected Noise to Output")
        for node in (wave, noise, lone):
            set_range(node, FIRST, LAST)

        gt.section("rows")
        open_panel(network, wave)
        open_panel(network, noise, only=False)
        gt.require(make_curve_editor_current(), "brought the curve editor's tab to the front")
        ok = yield ("until", lambda: channel_rows(wave) == ["wave"], WAIT_S)
        check(ok, "Wave shows its channel (%r)" % (channel_rows(wave),))
        ok = yield ("until", lambda: sorted(channel_rows(noise) or []) == ["noise", "wave"], WAIT_S)
        check(ok, "Noise shows its channel and the one it passes on (%r)" % (channel_rows(noise),))

        gt.section("values")
        unit = View(FIRST, LAST, -1.0, 1.0)
        gt.require(select_row(wave, "wave"), "selected the wave's row")
        press_frame_selected()
        ok = yield ("until", lambda: draws(unit, sine(1.0)), WAIT_S)
        image = grab_plot()
        check(ok, "the plot is drawn at the wave's value at ten frames (missed %r)" %
              (misses(image, unit, plot_hue(image), sine(1.0)),))
        check(bool(misses(image, unit, plot_hue(image), sine(0.5))), "the check tells another amplitude apart")
        gt.shot("channel_curve_view_wave.png")

        gt.section("edit")
        wave.getParam("amplitude").setValue(0.5)
        ok = yield ("until", lambda: draws(unit, sine(0.5)), WAIT_S)
        check(ok, "an amplitude edit redraws the plot, in the same view, with no viewer connected")
        gt.shot("channel_curve_view_edited.png")

        gt.section("read-only")
        x, y = 7, sine(0.5)(7)
        drag_over_plot(unit, (x, y), (x + 4, y - 0.6))
        ok = yield ("until", lambda: draws(unit, sine(0.5)), WAIT_S)
        check(ok, "dragging the plot leaves it where it was")
        check(wave.getParam("amplitude").getValue() == 0.5, "dragging the plot leaves the knob as it was")
        check(wave.getParam("amplitude").getNumKeys() == 0, "dragging the plot makes no key")

        gt.section("rename")
        wave.getParam("channelName").setValue("other")
        ok = yield ("until", lambda: channel_rows(wave) == ["other"], WAIT_S)
        check(ok, "a renamed channel's row follows (%r)" % (channel_rows(wave),))
        check(is_row_selected(wave, "other"), "the renamed row stays selected")
        ok = yield ("until", lambda: draws(unit, sine(0.5)), WAIT_S)
        check(ok, "the renamed channel stays drawn in the same view")
        wave.getParam("channelName").setValue("wave")
        ok = yield ("until", lambda: channel_rows(wave) == ["wave"], WAIT_S)
        check(ok, "the row follows the name back")

        gt.section("noise")
        wave.getParam("amplitude").setValue(1.0)
        gt.require(select_row(noise, "wave"), "selected the wave's row under Noise")
        ok = yield ("until", lambda: draws(unit, sine(1.0)), WAIT_S)
        check(ok, "Noise's plot of the wave follows an edit of the node above it")
        gt.require(select_row(noise, "noise"), "selected the noise's row")
        press_frame_selected()
        ok = yield ("until", lambda: plot_hue(grab_plot()) is not None, WAIT_S)
        check(ok, "the noise is drawn")
        gt.shot("channel_curve_view_noise.png")

        gt.section("network")
        open_panel(None, network)
        gt.require(make_curve_editor_current(), "the curve editor's tab is at the front")
        ok = yield ("until", lambda: sorted(channel_rows(network) or []) == ["noise", "wave"], WAIT_S)
        check(ok, "the network shows its Output's channels (%r)" % (channel_rows(network),))
        gt.require(select_row(network, "wave"), "selected the wave's row under the network")
        press_frame_selected()
        ok = yield ("until", lambda: draws(unit, sine(1.0)), WAIT_S)
        check(ok, "the network's plot is drawn at the wave's values")
        gt.shot("channel_curve_view_network.png")

        gt.section("error")
        open_panel(network, lone)
        gt.require(make_curve_editor_current(), "the curve editor's tab is at the front")
        ok = yield ("until", lambda: channel_rows(lone) == ["wave"], WAIT_S)
        gt.require(ok, "the unconnected Wave shows its channel")
        gt.require(select_row(lone, "wave"), "selected its row")
        press_frame_selected()
        ok = yield ("until", lambda: draws(unit, sine(1.0)), WAIT_S)
        gt.require(ok, "its plot is drawn")
        bright = brightness(grab_plot(), unit, sine(1.0))
        lone.getParam("period").setValue(0.0)
        ok = yield ("until", lambda: "period" in channels_text(lone), WAIT_S)
        check(ok, "the Channels row says what is wrong (%r)" % channels_text(lone))
        ok = yield ("until", lambda: brightness(grab_plot(), unit, sine(1.0)) < 0.8 * bright, WAIT_S)
        dimmed = brightness(grab_plot(), unit, sine(1.0))
        check(ok, "the last good plot is dimmed (%d, was %d)" % (dimmed, bright))
        check(draws(unit, sine(1.0)), "the last good plot stays drawn")
        gt.shot("channel_curve_view_error.png")

        # A node only keeps its error message while something asks for its channels.
        gt.section("subscription")
        check(bool(gt.node_error(lone)), "the node shows its error while its panel is open")
        gt.close_all_panels()
        ok = yield ("until", lambda: channels_item(lone) is None, WAIT_S)
        check(ok, "closing the panel removes the node's rows")
        ok = yield ("until", lambda: not gt.node_error(lone), WAIT_S)
        check(ok, "closing the panel ends the node's cooking")
        open_panel(network, lone)
        ok = yield ("until", lambda: bool(gt.node_error(lone)), WAIT_S)
        check(ok, "opening the panel cooks the node again")

        gt.section("spike")
        period = SPIKE_SAMPLES / FPS
        set_range(lone, 1.0, float(SPIKE_SAMPLES))
        lone.getParam("waveType").set("pulse")
        # One pulse in the whole range, wide enough for one sample only: frame 50000.
        lone.getParam("phase").setValue(0.500005)
        lone.getParam("bias").setValue(-1.0 + 2e-5)
        lone.getParam("period").setValue(period)
        ok = yield ("until", lambda: channels_text(lone) == "Channels" and channel_rows(lone) == ["wave"], WAIT_S)
        gt.require(ok, "the long pulse is made (%r)" % channels_text(lone))
        gt.require(select_row(lone, "wave"), "selected its row")
        press_frame_selected()
        wide = View(1.0, float(SPIKE_SAMPLES), 0.0, 1.0)
        flat = [SPIKE_SAMPLES * n // 10 for n in (1, 2, 3, 4, 6, 7, 8, 9)]
        ok = yield ("until", lambda: draws(wide, lambda _frame: 0.0, flat), WAIT_S)
        check(ok, "the pulse is zero away from the spike")
        image = grab_plot()
        missed = [v for v in (0.25, 0.5, 0.75, 1.0)
                  if misses(image, wide, plot_hue(image), lambda _frame: v, (SPIKE_SAMPLES // 2,))]
        check(not missed, "a spike of one sample in %d reaches its full height (missed %r)" % (SPIKE_SAMPLES, missed))
        gt.shot("channel_curve_view_spike.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
