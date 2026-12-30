"""A GUI test of the Particle Kernel Graph workflow: build a particle solver, make the graph its body,
dive in, wire Input 0 P -> Curl Noise -> Add (with force) -> Output force, and read the generated code
in View Code. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/particle-kernel-gui GUI_TEST_TIMEOUT=400 \
        Tests/gui/run-gui-test.sh Tests/gui/particle_kernel_graph_workflow.py <AppImage or build/fast/App/Natron>'

Graph: an empty point stream -> ParticleSolverBegin -> ParticleEmit (Source: a raised grid) ->
ParticleKernelGraph -> ParticleSolverEnd -> GeoToUSD. The emitter seeds from its node name, so the
same particles are born whether the graph is on or bypassed.

Checks:
  - the graph holds Input 0, Input 1 and an Output of the particle context and no Context, and its
    Run Over control is hidden;
  - the graph's Tab menu lists kernel_particle_Context and not the geometry kernel_Context;
  - the Output lists the particle attributes as ports, the Context lists the particle built-ins;
  - with the network built, the generated code calls curlnoise and has no error line;
  - at frame 24 the particles' positions differ from the same solver with the graph bypassed, and
    return to the first positions when the graph is switched on again;
  - View Code opens, and selecting the Curl Noise highlights lines within the code's line count.

Shots: particle-kernel-graph-default.png and particle-kernel-graph-network.png (the graph's
nodes), particle-kernel-graph-panel.png (the node's panel), particle-kernel-graph-view-code.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 380
SETTLE_MS = 500
GRAPH = "ParticleKernelGraph"
PARTICLE_CONTEXT = "kernel_particle_Context"
PARTICLE_INPUT = "kernel_particle_GraphInput"
PARTICLE_OUTPUT = "kernel_particle_Output"
GEOMETRY_CONTEXT = "kernel_Context"
FINAL_FRAME = 24
BIRTH_RATE = 500.0
LIFE = 3.0
GRID_HEIGHT = 0.5
EMPTY_STREAM = "int r = removepoint(0, @ptnum);"
SHAPE_GRID = 1
SHAPE_CUBE = 2
RUN_OVER_POINTS = 0
CURL_AMPLITUDE = 2.0
BUILTINS = ["ptnum", "numpt", "Frame", "Time", "TimeInc"]
ATTRIBUTES = ["P", "v", "force", "id", "age", "life", "mass", "pscale", "dead", "Cd", "Alpha"]
MIN_MOVE = 1e-4

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject, QRectF
    from PySide6.QtWidgets import QApplication, QDialog, QLabel, QLineEdit, QPushButton, QTabWidget

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg
    import tabtabtab_natron
    from pxr import Usd, UsdGeom

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    work_dir = os.path.join(gt.OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    # A child wrapper dies with a temporary parent wrapper, so every widget found is kept here.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def children(group, plugin_id):
        return [n for n in group.getChildren() if n.getPluginID() == plugin_id]

    def only(group, plugin_id):
        found = children(group, plugin_id)
        require(len(found) == 1, "the graph holds one %s (got %d)" % (plugin_id, len(found)))
        return found[0]

    def node_rect(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return QRectF(x, y, w, h)

    def make(plugin_id, x, y):
        node = sg.create(app, plugin_id, x, y)
        return node

    def fit_all(graph):
        """Frames every node (selection would narrow the fit to it) so the shots show the whole network."""
        app.clearSelection()
        QMetaObject.invokeMethod(graph, "centerOnAllNodes")
        QApplication.processEvents()

    def tab_menu_ids(view):
        popup, line_edit, list_view = yield from sg.open_tab_menu(view)
        require(popup is not None, "Tab opens the menu")
        ids = sg.listed_plugin_ids(tabtabtab_natron)
        sg.close_tab_menu(popup)
        yield ("sleep", SETTLE_MS)
        return ids

    def settings_panel(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        # The pane switches tabs through queued events, and the solver section's renders have just
        # run; one immediate lookup can miss the root graph that a retry finds.
        found = []

        def root_shown():
            root = sg.show_root_graph(app)
            if root is not None:
                found.append(hold(root))
            return root is not None

        ok = yield ("until", root_shown, POLL_TIMEOUT_S)
        graphs = [(w.objectName(), w.isVisible()) for w in gt.widgets_of("NodeGraph")]
        require(ok, "the main graph is shown (graphs: %r)" % graphs)
        root = found[-1]
        app.selectNode(node, True)
        QMetaObject.invokeMethod(root, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: settings_panel(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())
        return settings_panel(node)

    def show_page(panel, label):
        for tabs in [hold(t) for t in panel.findChildren(QTabWidget) if t.isVisible()]:
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == label:
                    tabs.tabBar().setCurrentIndex(i)
                    QApplication.processEvents()
                    return True
        return False

    def view_code_dialogs():
        win = hold(sg.main_window())
        return [hold(d) for d in win.findChildren(QDialog, "kernelCodeDialog") if d.isVisible()]

    def code_state(dialog):
        return (list(dialog.property("highlightedLines") or []),
                int(dialog.property("errorLine") or 0),
                int(dialog.property("lineCount") or 0))

    # The emitter: a grid raised a little.
    grid = make("GeoPrimitive", 400, 0)
    grid.getParam("type").setValue(SHAPE_GRID)
    raise_grid = make("GeoTransform", 400, 100)
    require(raise_grid.connectInput(0, grid), "connect the grid into the GeoTransform that raises it")
    raise_grid.getParam("translate").set(0.0, GRID_HEIGHT, 0.0)

    # The solver block: an empty stream in, createLoopPair's begin and end, the body between them.
    empty = make("GeoPrimitive", 0, 0)
    empty.getParam("type").setValue(SHAPE_CUBE)
    clear = make("GeoKernel", 0, 100)
    require(clear.connectInput(0, empty), "connect the cube into the kernel that removes its points")
    clear.getParam("runOver").setValue(RUN_OVER_POINTS)
    clear.getParam("snippet").setValue(EMPTY_STREAM)

    pair = app.createLoopPair("ParticleSolver", None, raise_grid)
    require(len(pair) == 3, "createLoopPair returns the begin, the end and the emitter (%d)" % len(pair))
    begin, end, source = pair
    begin.setPosition(0, 200)
    source.setPosition(0, 300)
    end.setPosition(0, 600)
    require(begin.connectInput(0, clear), "connect the empty stream into the ParticleSolverBegin")
    source.getParam("birthRate").setValue(BIRTH_RATE)
    source.getParam("life").setValue(LIFE)
    source.getParam("initialVelocity").set(0.0, 1.0, 0.0)

    builder = make(GRAPH, 0, 450)
    require(builder.connectInput(0, source), "connect the ParticleEmit into the %s" % GRAPH)
    end.disconnectInput(0)
    require(end.connectInput(0, builder), "connect the %s into the ParticleSolverEnd" % GRAPH)
    to_usd = make("GeoToUSD", 0, 700)
    require(to_usd.connectInput(0, end), "connect the ParticleSolverEnd into the GeoToUSD")
    probe = make("USDWrite", 300, 700)
    counter = [0]

    def read_positions(frame):
        """Flattens the GeoToUSD at frame to a fresh .usda and returns the Points prim's positions."""
        counter[0] += 1
        path = os.path.join(work_dir, "particles%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, to_usd), "connect the probe writer to the GeoToUSD")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)
        app.renderBlocking(probe, frame, frame)
        require(os.path.isfile(path), "the probe writer wrote %s" % path)
        stage = Usd.Stage.Open(path)
        for prim in stage.Traverse():
            if prim.IsA(UsdGeom.Points):
                return [tuple(p) for p in (UsdGeom.Points(prim).GetPointsAttr().Get(Usd.TimeCode(frame)) or [])]
        return []

    def largest_difference(a, b):
        if len(a) != len(b):
            return float("inf")
        return max((max(abs(p[i] - q[i]) for i in range(3)) for p, q in zip(a, b)), default=0.0)

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        gt.close_all_panels()
        app.getProjectParam("frameRange").set(1, FINAL_FRAME)

        gt.section("dive in")
        check(builder.getPluginID() == GRAPH, "the body is a %s" % GRAPH)
        run_over = builder.getParam("runOver")
        check(run_over is not None and not run_over.getIsVisible(), "Run Over is hidden: particles run over points only")
        graph = yield from pg.show_builder(app, builder)
        output = only(builder, PARTICLE_OUTPUT)
        inputs = children(builder, PARTICLE_INPUT)
        require(len(inputs) == 2, "the graph holds two particle Input nodes (got %d)" % len(inputs))
        labels = [n.getLabel() for n in inputs]
        require(sorted(labels) == ["Input0", "Input1"], "the graph's Inputs are Input0 and Input1 (got %r)" % labels)
        context = inputs[labels.index("Input0")]
        check(not children(builder, PARTICLE_CONTEXT), "the new graph holds no Context")
        check(not children(builder, "kernel_Output"), "the graph holds no geometry Output")
        rects = [node_rect(n) for n in inputs + [output]]
        check(all(not rects[i].intersects(rects[j]) for i in range(3) for j in range(i + 1, 3)),
              "the default nodes do not overlap (%r)" % rects)
        context_ports = pg.names(graph, "output", pg.full_name(builder, context))
        output_ports = pg.names(graph, "input", pg.full_name(builder, output))
        check(context_ports[:len(BUILTINS)] == BUILTINS or all(b in context_ports for b in BUILTINS),
              "Input 0 lists the particle built-ins (got %r)" % context_ports)
        check(all(a in context_ports for a in ATTRIBUTES), "Input 0 lists the particle attributes (got %r)" % context_ports)
        check(all(a in output_ports for a in ATTRIBUTES), "the Output lists the particle attributes (got %r)" % output_ports)
        fit_all(graph)
        yield ("sleep", SETTLE_MS)
        gt.shot("particle-kernel-graph-default.png")

        gt.section("tab menu")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        ids = yield from tab_menu_ids(graph)
        check(PARTICLE_CONTEXT in ids, "the Tab menu lists %s" % PARTICLE_CONTEXT)
        check(GEOMETRY_CONTEXT not in ids, "the Tab menu does not list the geometry %s" % GEOMETRY_CONTEXT)
        for wanted in ("kernel_CurlNoise", "kernel_Add"):
            check(wanted in ids, "the Tab menu lists %s" % wanted)

        gt.section("build the network")
        top = max(r.bottom() for r in rects) + 100
        curl = sg.create(app, "kernel_CurlNoise", 0, top, builder)
        add = sg.create(app, "kernel_Add", 0, top + 150, builder)
        output.setPosition(0, top + 300)
        curl.getParam("amplitude").setValue(CURL_AMPLITUDE)
        add.getParam("signature").set("vector")
        yield ("sleep", SETTLE_MS)
        sg.connect(context, "P", curl, "position")
        sg.connect(curl, "value", add, "input1")
        sg.connect(context, "force", add, "input2")
        sg.connect(add, "sum", output, "force")
        check(sg.input_source(output, "force") == add.getScriptName(), "Output force reads the Add")
        check(sg.input_source(curl, "position") == context.getScriptName(), "the Curl Noise reads Input 0")
        graph = yield from pg.show_builder(app, builder)
        fit_all(graph)
        yield ("sleep", SETTLE_MS)
        gt.shot("particle-kernel-graph-network.png")

        gt.section("running in the solver")
        graph_on = read_positions(FINAL_FRAME)
        check(len(graph_on) > 0, "frame %d: the solver holds particles (%d)" % (FINAL_FRAME, len(graph_on)))
        builder.getParam("disableNode").setValue(True)
        graph_off = read_positions(FINAL_FRAME)
        check(len(graph_off) == len(graph_on), "the same particles are born with the graph bypassed (%d, %d)"
              % (len(graph_off), len(graph_on)))
        moved = largest_difference(graph_on, graph_off)
        report("NOTE largest position difference at frame %d: %r" % (FINAL_FRAME, moved))
        check(moved > MIN_MOVE, "the curl force moves P compared with the graph bypassed (largest difference %r)" % moved)
        builder.getParam("disableNode").setValue(False)
        again = read_positions(FINAL_FRAME)
        check(largest_difference(again, graph_on) <= 1e-6,
              "switching the graph on again gives the first positions back (difference %r)" % largest_difference(again, graph_on))

        # Read once the solver has cooked the graph: a cook refreshes the knob with the code it ran.
        ok = yield ("until", lambda: "curlnoise" in str(builder.getParam("generatedCode").get()), POLL_TIMEOUT_S)
        check(ok, "the graph generates code that calls curlnoise (got %r)"
              % str(builder.getParam("generatedCode").get())[:300])
        check(int(builder.getParam("codeErrorLine").get()) == 0, "the generated code has no error line")

        gt.section("panel")
        panel = yield from open_panel(builder)
        check(show_page(panel, "Controls"), "the graph's panel has a Controls page")
        yield ("sleep", SETTLE_MS)
        gt.shot("particle-kernel-graph-panel.png")

        gt.section("view code")
        buttons = [hold(b) for b in panel.findChildren(QPushButton) if b.isVisible() and b.text() == "View Code"]
        require(len(buttons) == 1, "the graph's panel has a View Code button (got %d)" % len(buttons))
        buttons[0].click()
        ok = yield ("until", lambda: bool(view_code_dialogs()), POLL_TIMEOUT_S)
        require(ok, "View Code opens a dialog")
        dialog = view_code_dialogs()[0]
        graph = yield from pg.show_builder(app, builder)
        app.selectNode(curl, True)
        ok = yield ("until", lambda: bool(code_state(dialog)[0]), POLL_TIMEOUT_S)
        lines, error_line, line_count = code_state(dialog)
        check(ok, "selecting the Curl Noise highlights lines of the code (got %r)" % lines)
        check(line_count > 0 and all(1 <= n <= line_count for n in lines),
              "the highlighted lines %r lie within the %d lines of code" % (lines, line_count))
        check(error_line == 0, "a network that compiles has no error line (got %d)" % error_line)
        yield ("sleep", SETTLE_MS)
        gt.shot("particle-kernel-graph-view-code.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
