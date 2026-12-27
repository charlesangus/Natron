"""An Image Sample driving a grade, end to end at 1920x1080, with a long cook cancelled from the
Progress panel.

Builds Constant -> Grade1 -> Grade2 -> Write (.pfm). Grade1's multiply is 1 + 0.25*sin(frame), so
its output flickers. In a Curve Network, an Image Sample reads Grade1 (region mean over the whole
format) and an Export drives Grade2.whitePoint with its r, g, b, a curves in order; Grade2's gain
is the Constant's colour, so Grade2 divides the flicker out and its centre pixel is the same at
ten frames, while Grade1's is not. The curve editor plots the sampled r curve.

Then the curve range is made long and Grade1 is edited, which starts a cook long enough for the
Progress panel to list it. Clicking the task's Cancel removes it, no new cook starts, and a
blocking render of Grade2 writes nothing and logs an error naming the cancelled cook in the
network. Shortening the range again, an edit of the network, lets the render through, still
constant.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_image_sample.py <Natron binary>

Shots, one per state: curve_image_sample_network.png (the network's graph with the Image Sample's
panel), curve_image_sample_curve_editor.png (the sampled r curve plotted),
curve_image_sample_progress.png (the Progress panel listing the cook) and
curve_image_sample_cancelled.png (the error log with the failed render, the task gone).
"""
import math
import os
import sys
import time
import traceback
from array import array

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 420
SETTLE_MS = 500
FPS = 24.0
FIRST, LAST = 1, 25
COLOUR = (0.5, 0.4, 0.3, 1.0)
FLICKER = "1 + 0.25*sin(frame)"
OFFSET = 0.05
# Each sample renders the whole format once, so this many samples keep the cook running for far
# longer than the Progress panel needs before it lists a task (a 4 s estimate after 1 s).
LONG_END = 20000
CONSTANT_TOLERANCE = 1e-4
FLICKER_MIN = 0.01
TASK_WAIT_S = 60.0
QUIET_S = 5.0
PROGRESS_CONTROLS_COLUMN = 3
PROGRESS_MESSAGE_COLUMN = 6
COOKING = "Cooking "

try:
    from PySide6.QtCore import QMetaObject, Q_ARG
    from PySide6.QtWidgets import QApplication, QTextBrowser, QTreeView, QWidget

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    import knob_edit_common as ke
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    work_dir = os.path.join(gt.OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    _keepalive = {}

    def hold(key, widget):
        if widget is not None:
            _keepalive[key] = widget
        return widget

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        constant = None
        grade1 = None
        grade2 = None
        writer = None
        network = None
        sample = None
        export = None
        renders = 0
        offset = 0.0

    S = Session()

    def sampled_r(frame):
        """The r curve the Image Sample makes: the mean of Grade1's output, which is uniform."""
        return (1.0 + 0.25 * math.sin(frame)) * COLOUR[0] + S.offset

    def white_point_driver():
        return str(S.grade2.getParam("whitePoint").getCurveDriver(0) or "")

    def read_pfm(path):
        with open(path, "rb") as f:
            data = f.read()
        fields = []
        pos = 0
        while len(fields) < 4:
            while data[pos:pos + 1].isspace():
                pos += 1
            end_pos = pos
            while end_pos < len(data) and not data[end_pos:end_pos + 1].isspace():
                end_pos += 1
            if end_pos == pos:
                return None
            fields.append(data[pos:end_pos])
            pos = end_pos + 1
        if fields[0] != b"PF":
            return None
        width, height = int(fields[1]), int(fields[2])
        values = array("f")
        values.frombytes(data[pos:pos + 12 * width * height])
        if len(values) != 3 * width * height:
            return None
        if (float(fields[3]) < 0) != (sys.byteorder == "little"):
            values.byteswap()
        return width, height, values

    def next_path(label):
        S.renders += 1
        path = os.path.join(work_dir, "curve_image_sample_%s_%d.pfm" % (label, S.renders))
        if os.path.exists(path):
            os.remove(path)
        return path

    def render(source, frame, label):
        """Renders frame of source to a fresh .pfm. Returns (path, centre RGB or None when nothing
        was written)."""
        path = next_path(label)
        S.writer.getParam("filename").setValue(path)
        if S.writer.getInput(0) is not None:
            S.writer.disconnectInput(0)
        require(S.writer.connectInput(0, source), "the Write reads " + source.getScriptName())
        app.renderBlocking(S.writer, frame, frame)
        if not os.path.isfile(path):
            return path, None
        image = read_pfm(path)
        if image is None:
            return path, None
        width, height, values = image
        i = 3 * ((height // 2) * width + width // 2)
        return path, tuple(values[i:i + 3])

    def gui_widget():
        found = gt.widgets_of("Gui")
        return hold("gui", found[0] if found else None)

    def show_error_log():
        """Shows the error log window and returns its text."""
        QMetaObject.invokeMethod(gui_widget(), "showErrorLog")
        QApplication.processEvents()
        text = ""
        for w in gt.widgets_of("LogWindow"):
            hold("log window", w)
            for browser in w.findChildren(QTextBrowser):
                text += browser.toPlainText()
        return text

    def visible_log_windows():
        found = []
        for w in gt.widgets_of("LogWindow"):
            try:
                if w.isVisible():
                    found.append(w)
            except RuntimeError:
                continue
        return found

    def hide_error_log():
        for w in gt.widgets_of("LogWindow"):
            w.hide()
        QApplication.processEvents()

    def error_log():
        text = show_error_log()
        hide_error_log()
        return text

    def bring_tab_to_front(class_name, word):
        """Makes the tab holding the first class_name widget current in its pane."""
        found = gt.widgets_of(class_name)
        hold("tab " + class_name, found[:1])
        pane = found[0] if found else None
        while pane is not None and gt.class_name(pane) != "TabWidget":
            pane = pane.parentWidget()
        if pane is None:
            return False
        hold("pane " + class_name, pane)
        for bar in pane.findChildren(QWidget):
            if gt.class_name(bar) != "TabBar":
                continue
            for i in range(bar.count()):
                if word in bar.tabText(i).lower():
                    QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                    QApplication.processEvents()
                    return True
        return False

    def progress_panel():
        found = gt.widgets_of("ProgressPanel")
        return hold("progress panel", found[0] if found else None)

    def cook_rows():
        """(table, row, name, message) of every Progress panel row for a curve cook. The panel and
        table wrappers are held: an item view's wrapper dies with a temporary parent wrapper."""
        rows = []
        for panel in gt.widgets_of("ProgressPanel"):
            hold("progress panel", panel)
            for table in panel.findChildren(QTreeView):
                hold("progress table", table)
                model = table.model()
                if model is None:
                    continue
                for row in range(model.rowCount()):
                    message = str(model.index(row, PROGRESS_MESSAGE_COLUMN).data() or "")
                    if message.startswith(COOKING):
                        rows.append((table, row, str(model.index(row, 0).data() or ""), message))
        return rows

    def network_cook_rows():
        labels = (S.network.getLabel(), S.sample.getLabel(), S.export.getLabel())
        return [r for r in cook_rows() if r[2] in labels or any(r[3] == COOKING + label for label in labels)]

    def cancel_button(row):
        table, index = row[0], row[1]
        controls = table.indexWidget(table.model().index(index, PROGRESS_CONTROLS_COLUMN))
        if controls is None:
            return None
        hold("progress controls", controls)
        return hold("progress cancel", controls.findChild(QWidget, "progressTaskCancelButton"))

    def state_build():
        gt.section("build")
        S.constant = sgu.create(app, "Constant", 0, -300)
        S.constant.getParam("color").set(*COLOUR)
        S.grade1 = sgu.create(app, "Grade", 0, -150)
        require(S.grade1.getScriptName() == "Grade1", "the first Grade is Grade1 (%s)" % S.grade1.getScriptName())
        check(S.grade1.connectInput(0, S.constant), "Grade1 reads the Constant")
        multiply = S.grade1.getParam("multiply")
        for d in range(3):
            check(multiply.setExpression(FLICKER, False, d), "Grade1.multiply dimension %d is %s" % (d, FLICKER))
        S.grade2 = sgu.create(app, "Grade", 0, 0)
        require(S.grade2.getScriptName() == "Grade2", "the second Grade is Grade2 (%s)" % S.grade2.getScriptName())
        check(S.grade2.connectInput(0, S.grade1), "Grade2 reads Grade1")
        S.grade2.getParam("gain").set(*COLOUR)
        S.writer = app.createWriter(next_path("setup"))
        require(S.writer is not None, "created a .pfm Write")
        S.writer.setPosition(0, 150)

        S.network = sgu.create(app, "CurveNetwork", 300, -150)
        S.sample = sgu.create(app, "curve_ImageSample", 0, -200, S.network)
        S.export = sgu.create(app, "curve_Export", 0, -100, S.network)
        S.sample.getParam("curveRange").set("custom")
        S.sample.getParam("start").setValue(FIRST)
        S.sample.getParam("end").setValue(LAST)
        S.sample.getParam("source").setValue(S.grade1.getScriptName())
        check(cp.connect(S.sample, S.export, "in"), "the Export reads the Image Sample")
        S.export.getParam("match").set("inOrder")
        S.export.getParam("targets").setValue("Grade2.whitePoint")
        ok = yield ("until", lambda: bool(white_point_driver()), cp.WAIT_S)
        require(ok, "the Export drives Grade2.whitePoint (driver %r)" % white_point_driver())
        check(not gt.node_error(S.sample), "the Image Sample has no error (%r)" % gt.node_error(S.sample))
        check(not gt.node_error(S.export), "the Export has no error (%r)" % gt.node_error(S.export))
        size = S.sample.getParam("size").get()
        check(size.x > 0 and size.y > 0, "setting Source fills the region from Grade1's format (%r x %r)" % (size.x, size.y))

    def state_network():
        gt.section("network")
        require(sgu.open_graph(app, S.network), "opened the network's graph")
        check(cp.open_panel(app, S.network, S.sample), "opened the Image Sample's panel")
        yield ("sleep", SETTLE_MS)
        graph = sgu.graph_of(S.network)
        hold("network graph", graph)
        check(graph is not None and graph.isVisible(), "the network's graph is showing")
        check(bool(cp.visible_panels()), "the Image Sample's panel is showing")
        cp.check_fits("network")
        gt.shot("curve_image_sample_network.png")

    def state_constant():
        gt.section("constant")
        values = {}
        for frame in cp.FRAMES:
            path, centre = render(S.grade2, frame, "grade2")
            check(centre is not None, "frame %d: Grade2 rendered %s" % (frame, path))
            if centre is not None:
                values[frame] = centre
        report("NOTE Grade2 centre pixels: %r" % values)
        if values:
            first = values[min(values)]
            spread = max(abs(v[c] - first[c]) for v in values.values() for c in range(3))
            check(len(values) == len(cp.FRAMES) and spread <= CONSTANT_TOLERANCE,
                  "Grade2's centre pixel is the same at %d frames to %g (spread %g)"
                  % (len(cp.FRAMES), CONSTANT_TOLERANCE, spread))
        flicker = []
        for frame in cp.FRAMES[:2]:
            _path, centre = render(S.grade1, frame, "grade1")
            flicker.append(centre)
        check(None not in flicker and abs(flicker[0][0] - flicker[1][0]) >= FLICKER_MIN,
              "Grade1's centre pixel flickers between frames %d and %d (%r)" % (cp.FRAMES[0], cp.FRAMES[1], flicker))
        frame = cp.FRAMES[0]
        driven = S.grade2.getParam("whitePoint").getValueAtTime(frame, 0)
        check(abs(driven - sampled_r(frame)) <= CONSTANT_TOLERANCE,
              "Grade2.whitePoint.r is the sampled r curve at frame %d (%r, want %r)" % (frame, driven, sampled_r(frame)))
        yield ("sleep", 0)

    def state_curve_editor():
        gt.section("curve editor")
        check(cp.open_panel(app, S.network, S.sample), "opened the Image Sample's panel")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        yield ("sleep", SETTLE_MS)
        ok, control, missed = yield from cp.show(S.sample, "r", sampled_r, FIRST, LAST)
        check(ok, "the curve editor plots the r curve at Grade1's mean (missed %r)" % (missed,))
        check(control, "the check tells a shifted plot apart")
        cp.check_fits("curve editor")
        gt.shot("curve_image_sample_curve_editor.png")

    def state_cancel():
        gt.section("cancel")
        check(bring_tab_to_front("ProgressPanel", "progress"), "brought the Progress panel to the front")
        S.sample.getParam("end").setValue(LONG_END)
        previous = S.offset
        S.offset = OFFSET
        S.grade1.getParam("offset").set(S.offset, S.offset, S.offset, 0.0)
        started = time.time()
        ok = yield ("until", lambda: bool(network_cook_rows()), TASK_WAIT_S)
        require(ok, "the Progress panel lists the network's cook within %gs (rows %r)"
                % (TASK_WAIT_S, [r[2:] for r in cook_rows()]))
        rows = network_cook_rows()
        report("NOTE the cook was listed after %.1fs: %r" % (time.time() - started, [r[2:] for r in rows]))
        check(len(rows) == 1, "the Progress panel lists one cook for the network (%r)" % [r[2:] for r in rows])
        bring_tab_to_front("ProgressPanel", "progress")
        yield ("sleep", SETTLE_MS)
        panel = progress_panel()
        check(panel is not None and panel.isVisible(), "the Progress panel is showing")
        button = cancel_button(network_cook_rows()[0]) if network_cook_rows() else None
        require(button is not None and button.isVisible(), "the cook's row has a visible Cancel button")
        gt.shot("curve_image_sample_progress.png")

        before = error_log()
        button = cancel_button(network_cook_rows()[0]) if network_cook_rows() else None
        require(button is not None, "the cook is still listed when Cancel is clicked")
        button.click()
        ok = yield ("until", lambda: not network_cook_rows(), cp.WAIT_S)
        check(ok, "clicking Cancel removes the cook from the Progress panel (%r)" % [r[2:] for r in network_cook_rows()])

        restarted = yield ("until", lambda: bool(network_cook_rows()), QUIET_S)
        check(not restarted, "no new cook starts in the %gs after the cancel (%r)"
              % (QUIET_S, [r[2:] for r in network_cook_rows()]))

        def previous_r(frame):
            return (1.0 + 0.25 * math.sin(frame)) * COLOUR[0] + previous

        # Framing again would change the editor's demand, so the view framed before the edit is read.
        check(cp.make_curve_editor_current(), "brought the curve editor to the front after the cancel")
        yield ("sleep", SETTLE_MS)
        view = cp.sample_view(previous_r, FIRST, LAST)
        kept = yield ("until", lambda: cp.draws(view, previous_r), cp.WAIT_S)
        image = cp.grab_plot()
        edited = cp.misses(image, view, cp.plot_hue(image), sampled_r)
        check(kept, "after the cancel the curve editor still plots the r curve from before the edit")
        check(bool(edited), "after the cancel the curve editor does not plot the edited r curve")

        path, centre = render(S.grade2, cp.FRAMES[0], "cancelled")
        check(centre is None and not os.path.exists(path), "after the cancel, rendering Grade2 writes nothing (%s)" % path)
        after = show_error_log()
        added = after[len(before):] if after.startswith(before) else after
        report("NOTE error log after the cancelled render: %r" % added[-600:])
        name = S.network.getScriptName()
        check("Nothing was rendered" in added, "the error log says the render failed (%r)" % added[-300:])
        check(("The cook of " + name) in added and "was cancelled" in added,
              "the failure names the cancelled cook in %s (%r)" % (name, added[-300:]))
        ok = yield ("until", lambda: bool(visible_log_windows()), cp.WAIT_S)
        check(ok, "the error log window is showing")
        check(not network_cook_rows(), "the Progress panel lists no cook for the network")
        yield ("sleep", SETTLE_MS)
        gt.shot("curve_image_sample_cancelled.png")
        hide_error_log()

    def state_render_again():
        gt.section("render again")
        S.sample.getParam("end").setValue(LAST)
        values = {}
        for frame in cp.FRAMES[:3]:
            path, centre = render(S.grade2, frame, "again")
            check(centre is not None, "after an edit to the network, Grade2 renders frame %d (%s)" % (frame, path))
            if centre is not None:
                values[frame] = centre
        report("NOTE Grade2 centre pixels after the edit: %r" % values)
        if values:
            first = values[min(values)]
            spread = max(abs(v[c] - first[c]) for v in values.values() for c in range(3))
            check(spread <= CONSTANT_TOLERANCE, "after the edit Grade2's centre pixel is still constant (spread %g)" % spread)
        check(not gt.node_error(S.sample), "the Image Sample has no error after the edit (%r)" % gt.node_error(S.sample))
        yield ("sleep", 0)

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        ke.use_app(app)
        for name, state in (("build", state_build), ("network", state_network), ("constant", state_constant),
                            ("curve editor", state_curve_editor), ("cancel", state_cancel),
                            ("render again", state_render_again)):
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
