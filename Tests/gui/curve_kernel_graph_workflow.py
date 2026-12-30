"""Curve kernels inside a Curve Network, used at 1920x1080.

Builds a Wave feeding a Curve Kernel whose snippet is @V *= 2, and a Curve Kernel Graph that the
script dives into to build Input 0's V -> Multiply by 2 -> the Output's V, the Multiply between the
graph's Input nodes and its Output, none overlapping another; Input 0 offers the curve builtins and
V, Input 1 only Frame, Time and V, and neither geometry attributes; the Output draws exactly one
input port, V. Both curves are
read off the curve editor's pixels against twice the wave's own formula, so the graph's curve
equals the Curve Kernel's. The kernel graph's View Code then opens on the generated code, and selecting
the Multiply highlights lines within it.

A plot is read off the pixels of the curve editor, so values agree to a few pixels, not exactly.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_kernel_graph_workflow.py <Natron binary>

Shots, one per state: curve_kernel_panel.png (the Curve Kernel's panel),
curve_kernel_graph_inside.png (the kernel graph's own network) and
curve_kernel_graph_view_code.png (View Code over the kernel graph).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 400
SETTLE_MS = 500
FPS = 24.0
FIRST, LAST = 1, 25
FACTOR = 2.0
SNIPPET = "@V *= 2;"
ATTRIBUTE = "V"
# The code the Output emits for its V.
OUTPUT_WRITE = "f@V = "
CURVE_OUTPUTS = ["I", "C", "NumSamples", "NumCurves", "Frame", "Time", "V"]
# Input 1 cannot read its counts in the curve kernel language.
SECOND_INPUT_OUTPUTS = ["Frame", "Time", "V"]
# Room between the Input column and the nodes the script adds, and between those nodes.
COLUMN_GAP = 120
ROW_GAP = 60

try:
    import math

    from PySide6.QtCore import QPointF
    from PySide6.QtWidgets import QApplication, QDialog, QLabel, QPushButton

    import guitest as gt
    import port_graph_util as pg
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from curve_editor_rows import curve_rows, view
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child wrapper dies with a temporary parent wrapper, so every widget and node found is kept here.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def doubled(frame):
        """Twice the Wave node's sine at its defaults: a period of one second, no phase, bias or offset."""
        return FACTOR * math.sin(2.0 * math.pi * frame / FPS)

    def children_of(group, plugin_id):
        return [hold(n) for n in group.getChildren() if n.getPluginID() == plugin_id]

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    def panel_labels():
        labels = set()
        for panel in cp.visible_panels():
            labels |= set(w.text().strip().rstrip(":") for w in panel.findChildren(QLabel) if w.isVisible())
        return labels

    def view_code_dialogs():
        win = hold(sgu.main_window())
        return [hold(d) for d in win.findChildren(QDialog, "kernelCodeDialog") if d.isVisible()] if win is not None else []

    def code_state(dialog):
        return (list(dialog.property("highlightedLines") or []),
                int(dialog.property("errorLine") or 0),
                int(dialog.property("lineCount") or 0))

    def multiplier_knob(multiply):
        """The knob behind Multiply's unconnected input2: a typed knob per signature type when the
        port takes more than one type."""
        for name in ("input2_float", "input2"):
            knob = multiply.getParam(name)
            if knob is not None:
                return knob
        return None

    def bounds(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def overlapping(a, b):
        ax, ay, aw, ah = bounds(a)
        bx, by, bw, bh = bounds(b)
        return ax < bx + bw and bx < ax + aw and ay < by + bh and by < ay + ah

    def frame_all(graph, nodes):
        """Centres the graph on the box around nodes, which fits the view at the default zoom."""
        boxes = [bounds(n) for n in nodes]
        left = min(b[0] for b in boxes)
        top = min(b[1] for b in boxes)
        right = max(b[0] + b[2] for b in boxes)
        bottom = max(b[1] + b[3] for b in boxes)
        graph.centerOn(QPointF((left + right) / 2.0, (top + bottom) / 2.0))
        QApplication.processEvents()

    def check_plot(node, label):
        ok, control, missed = yield from cp.show(node, "wave", doubled, FIRST, LAST)
        check(ok, "%s's wave is drawn at twice the wave's values (missed %r)" % (label, missed))
        check(control, "the check of %s tells a shifted plot apart" % label)

    class Session:
        network = None
        wave = None
        curveKernel = None
        kernel = None
        multiply = None

    S = Session()

    def state_curve_kernel():
        gt.section("curve kernel")
        S.network = hold(sgu.create(app, "CurveNetwork", 0, 0))
        yield from pg.show_builder(app, S.network)
        outputs = children_of(S.network, "curve_Output")
        require(len(outputs) == 1, "the network has an Output")
        S.wave = hold(sgu.create(app, "curve_Wave", 0, -300, S.network))
        S.curveKernel = hold(sgu.create(app, "curve_Kernel", 0, -150, S.network))
        outputs[0].setPosition(0, 0)
        check(cp.connect(S.wave, S.curveKernel, "in"), "the Curve Kernel reads Wave")
        check(outputs[0].connectInput(0, S.curveKernel), "Output reads the Curve Kernel")
        S.curveKernel.getParam("snippet").setValue(SNIPPET)
        yield ("sleep", SETTLE_MS)
        check(not gt.node_error(S.curveKernel), "the Curve Kernel has no error (%r)" % gt.node_error(S.curveKernel))

        check(cp.open_panel(app, S.network, S.curveKernel), "opened the Curve Kernel's panel")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        check(view(S.curveKernel), "the network views the Curve Kernel")
        ok = yield ("until", lambda: curve_rows(S.curveKernel) == ["wave"], cp.WAIT_S)
        check(ok, "the Curve Kernel shows one curve row, wave (%r)" % (curve_rows(S.curveKernel),))
        yield from check_plot(S.curveKernel, "the Curve Kernel")
        labels = panel_labels()
        check("Snippet" in labels, "the Curve Kernel's panel shows Snippet (%r)" % sorted(labels)[:20])
        check("Scope" in labels, "the Curve Kernel's panel shows Scope")
        cp.check_fits("curve kernel")
        gt.shot("curve_kernel_panel.png")

    def state_kernel_graph():
        gt.section("kernel graph")
        S.kernel = hold(sgu.create(app, "curve_KernelGraph", 300, -150, S.network))
        check(cp.connect(S.wave, S.kernel, "in"), "the Curve Kernel Graph reads Wave")
        gt.close_all_panels()
        graph = yield from pg.show_builder(app, S.kernel)
        inputs = children_of(S.kernel, "kernel_curve_GraphInput")
        check(len(inputs) == 2, "the kernel graph holds two Input nodes (got %d)" % len(inputs))
        check(not children_of(S.kernel, "kernel_Output"), "the kernel graph holds no geometry Output")
        outputs = children_of(S.kernel, "kernel_curve_Output")
        require(len(outputs) == 1, "the kernel graph holds a curve Output (got %d)" % len(outputs))
        output = outputs[0]
        yield ("sleep", SETTLE_MS)
        inner_name = lambda node: "%s.%s" % (pg.full_name(S.network, S.kernel), node.getScriptName())
        drawn = [pg.names(graph, "output", inner_name(node)) for node in inputs]
        check(sorted(drawn) == sorted([CURVE_OUTPUTS, SECOND_INPUT_OUTPUTS]),
              "one Input offers the curve builtins and V, the other only Frame, Time and V (%r)" % (drawn,))
        first = [node for node, names in zip(inputs, drawn) if names == CURVE_OUTPUTS]
        require(len(first) == 1, "one Input is Input 0")
        first = first[0]
        output_ports = pg.names(graph, "input", inner_name(output))
        check(output_ports == [ATTRIBUTE], "the Output tile draws exactly one input port, V (%r)" % (output_ports,))
        check(list(output.getPorts()) == [ATTRIBUTE], "the Output's ports are exactly V (%r)" % (list(output.getPorts()),))
        built_ins = inputs + outputs
        for i, a in enumerate(built_ins):
            for b in built_ins[i + 1:]:
                check(not overlapping(a, b), "the new graph's %s and %s do not overlap" % (a.getLabel(), b.getLabel()))

        # The Multiply sits in its own column between the Inputs and the Output, which moves right when it would touch it.
        column_x = max(bounds(n)[0] + bounds(n)[2] for n in inputs) + COLUMN_GAP
        row_y = min(bounds(n)[1] for n in inputs)
        S.multiply = hold(sgu.create(app, "kernel_Multiply", column_x, row_y, S.kernel))
        S.multiply.getParam("signature").set("float")
        yield ("sleep", SETTLE_MS)
        output_x = bounds(S.multiply)[0] + bounds(S.multiply)[2] + COLUMN_GAP
        if bounds(output)[0] < output_x:
            output.setPosition(output_x, row_y)
            yield ("sleep", SETTLE_MS)
        sgu.connect(first, ATTRIBUTE, S.multiply, "input1")
        sgu.connect(S.multiply, "product", output, ATTRIBUTE)
        yield ("sleep", SETTLE_MS)
        knob = multiplier_knob(S.multiply)
        require(knob is not None, "the Multiply has a knob for input2")
        knob.setValue(FACTOR)
        check(sgu.input_source(S.multiply, "input1") == first.getScriptName(), "the Multiply reads Input 0's V")
        check(sgu.input_source(output, ATTRIBUTE) == S.multiply.getScriptName(), "the Output's V reads the Multiply")

        ok = yield ("until", lambda: OUTPUT_WRITE in str(S.kernel.getParam("generatedCode").get()), cp.WAIT_S)
        check(ok, "the kernel graph generates code in which the Output writes %s" % ATTRIBUTE)
        check(int(S.kernel.getParam("codeErrorLine").get()) == 0, "the generated code has no error line")
        check(not gt.node_error(S.kernel), "the kernel graph has no error (%r)" % gt.node_error(S.kernel))
        output_ports = pg.names(graph, "input", inner_name(output))
        check(output_ports == [ATTRIBUTE], "the connected Output tile still draws exactly one input port, V (%r)" % (output_ports,))
        everything = built_ins + [S.multiply]
        for i, a in enumerate(everything):
            for b in everything[i + 1:]:
                check(not overlapping(a, b), "%s and %s do not overlap" % (a.getLabel(), b.getLabel()))
        frame_all(graph, everything)
        yield ("sleep", SETTLE_MS)
        cp.check_fits("kernel graph")
        gt.shot("curve_kernel_graph_inside.png")

        gt.section("kernel graph curve")
        yield from pg.show_builder(app, S.network)
        check(cp.open_panel(app, S.network, S.kernel), "opened the Curve Kernel Graph's panel")
        check(cp.open_panel(app, S.network, S.curveKernel, only=False), "opened the Curve Kernel's panel")
        check(cp.make_curve_editor_current(), "brought the curve editor to the front")
        check(view(S.kernel), "the network views the Curve Kernel Graph")
        ok = yield ("until", lambda: curve_rows(S.kernel) == ["wave"], cp.WAIT_S)
        check(ok, "the Curve Kernel Graph shows one curve row, wave (%r)" % (curve_rows(S.kernel),))
        yield from check_plot(S.kernel, "the Curve Kernel Graph")
        yield from check_plot(S.curveKernel, "the Curve Kernel beside it")

    def state_view_code():
        gt.section("view code")
        graph = yield from pg.show_builder(app, S.network)
        ok = yield from sgu.focus_graph(graph)
        require(ok, "the network's graph is active")
        check(cp.open_panel(app, S.network, S.kernel), "opened the Curve Kernel Graph's panel")
        ok = yield ("until", lambda: bool(cp.visible_panels()), cp.WAIT_S)
        require(ok, "the properties panel is showing")

        def view_code_buttons():
            panels = [hold(p) for p in cp.visible_panels()]
            return [hold(b) for p in panels for b in p.findChildren(QPushButton)
                    if b.isVisible() and b.text() == "View Code"]

        ok = yield ("until", lambda: len(view_code_buttons()) == 1, cp.WAIT_S)
        buttons = view_code_buttons()
        require(len(buttons) == 1, "the Curve Kernel Graph's panel has a View Code button (got %d)" % len(buttons))
        buttons[0].click()
        ok = yield ("until", lambda: bool(view_code_dialogs()), cp.WAIT_S)
        require(ok, "View Code opens a dialog")
        dialog = view_code_dialogs()[0]
        yield from pg.show_builder(app, S.kernel)
        app.selectNode(S.multiply, True)
        ok = yield ("until", lambda: bool(code_state(dialog)[0]), cp.WAIT_S)
        lines, error_line, line_count = code_state(dialog)
        check(ok, "selecting the Multiply highlights lines of the code (got %r)" % lines)
        check(line_count > 0 and all(1 <= n <= line_count for n in lines),
              "the highlighted lines %r lie within the %d lines of code" % (lines, line_count))
        check(error_line == 0, "a network that compiles has no error line (got %d)" % error_line)
        report("NOTE View Code: %d lines, highlighted %r" % (line_count, lines))
        yield ("sleep", SETTLE_MS)
        cp.check_fits("view code")
        gt.shot("curve_kernel_graph_view_code.png")
        dialog.close()
        yield ("sleep", SETTLE_MS)

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("curve kernel", state_curve_kernel), ("kernel graph", state_kernel_graph),
                            ("view code", state_view_code)):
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
