"""A GUI test of the Geo Kernel Graph workflow: create it from the geometry toolbar, dive in, build
Input 0 P -> Noise x Parameter -> Output P, animate the Parameter, break a node's types and read the
generated code in View Code. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/geo-kernel-gui GUI_TEST_TIMEOUT=400 \
        Tests/gui/run-gui-test.sh Tests/gui/geo_kernel_graph_workflow.py <AppImage or build/fast/App/Natron>'

Checks:
  - the toolbar's Script submenu creates a Geo Kernel Graph, which holds Input 1 below Input 0 and
    an Output about five node widths to their right, top-aligned with Input 0, none overlapping,
    and no Context;
  - the kernel graph's Tab menu lists kernel nodes (and Backdrop, Dot) only, and a
    USDMaterialBuilder's Tab menu lists none;
  - inside the kernel graph the toolbar has a button with an icon per kernel category, listing its
    node types directly, and the mode button reads Toolbar Mode: Kernel;
  - the Parameter named amp is promoted to the graph's panel, and keyframed there the points the
    Geometry Spreadsheet shows differ from frame to frame;
  - View Code highlights the lines of the selected node within the code's line count;
  - a type mismatch posts an error on the mismatched node alone, and the graph reports it, with
    no line of the code failing to compile; a syntax error in a Code node puts the error line among
    that node's highlighted lines;
  - the Tab menu lists For Loop and While Loop as pairs, with no separate Begin or End entry;
    each pair is created together, named, the End reading the Begin and placed right of it, and the
    node graph draws the loop's outline round both, with the Begin's wedge on its right and the
    End's on its left; each Begin shows an iteration output, the For Loop Begin has Iterations,
    Start and Step and an iterations port, the For Loop End a stopCondition port, and both While
    Loop nodes a condition port;

Shots: geo-kernel-graph-default.png (the new graph's nodes), geo-kernel-graph-panel.png (the graph and its panel), geo-kernel-graph-toolbar.png, geo-kernel-graph-view-code.png and
geo-kernel-graph-loops.png (the two loop pairs and their outlines).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 380
SETTLE_MS = 500
GRAPH = "GeoKernelGraph"
KERNEL_PREFIX = "kernel_"
TAB_UTILITIES = ("Backdrop", "Dot", "Input")
PARAMETER = "amp"
AMPLITUDES = ((1, 0.0), (3, 1.0), (5, 2.0))
SPREADSHEET = "geometrySpreadsheet"
SHEET_ROWS = 16
GRID = 9
PROP_GROUPING = "natronGrouping"
KERNEL_CATEGORIES = ["Arithmetic", "Constant", "Context", "Logic", "Matrix", "Noise", "Structure", "Trigonometry",
                     "Vector"]
KERNEL_MODE = "Toolbar Mode: Kernel"
FOR_BOUNDS = (("iterations", 4), ("start", 0), ("step", 1))
LOOP_PAIRS = (("ForLoop", "kernel_ForLoopBegin", "kernel_ForLoopEnd"),
              ("WhileLoop", "kernel_WhileLoopBegin", "kernel_WhileLoopEnd"))

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject, QPointF, QRectF
    from PySide6.QtWidgets import QApplication, QDialog, QLabel, QLineEdit, QPushButton, QTabWidget, QTableView, QToolBar, QToolButton, QWidget

    import NatronGui
    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg
    import tabtabtab_natron

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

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

    def nodes_menu_action(plugin_id):
        def walk(menu):
            for a in menu.actions():
                sub = gt.menu_of(a)
                if sub is not None:
                    found = walk(sub)
                    if found is not None:
                        return found
                elif a.property("natronPluginID") == plugin_id:
                    return a
            return None
        return walk(NatronGui.natron.nodesMenu())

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
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(root, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: settings_panel(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())
        return settings_panel(node)

    def panel_has_label(panel, text):
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible() and w.text().strip().rstrip(":") == text:
                    return True
            except RuntimeError:
                continue
        return False

    def page_tabs(panel):
        return [hold(t) for t in panel.findChildren(QTabWidget) if t.isVisible()]

    def current_page(panel):
        for tabs in page_tabs(panel):
            return tabs.tabText(tabs.currentIndex()).replace("&", "")
        return None

    def show_page(panel, label):
        for tabs in page_tabs(panel):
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

    def message_of(node):
        return str(node.getPersistentMessage() or "")

    def panel_sheet():
        panels = gt.widgets_of("GeoSpreadsheetPanel")
        return hold(panels[0]) if panels else None

    def sheet_child(cls, name):
        panel = panel_sheet()
        try:
            return hold(panel.findChild(cls, name)) if panel is not None else None
        except RuntimeError:
            return None

    def sheet_signature():
        """The text of the table's first rows, "" until the sheet has read numbers and settled."""
        panel = panel_sheet()
        table = sheet_child(QTableView, SPREADSHEET + "Table")
        if panel is None or table is None or table.model() is None:
            return ""
        if panel.property("natronGeometrySpreadsheetBusy") or panel.property("natronGeometrySpreadsheetStale"):
            return ""
        model = table.model()
        cells = []
        for r in range(min(model.rowCount(), SHEET_ROWS)):
            for c in range(model.columnCount()):
                cells.append(str(model.data(model.index(r, c))))
        text = "|".join(cells)
        return text if any(ch.isdigit() for ch in text) else ""

    def sheet_after(previous):
        """Waits for the sheet to show numbers that differ from previous; returns them, or previous on a timeout."""
        found = {"sig": previous}

        def changed():
            sig = sheet_signature()
            if sig and sig != previous:
                found["sig"] = sig
                return True
            return False
        ok = yield ("until", changed, POLL_TIMEOUT_S)
        return ok, found["sig"]

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def mode_button():
        win = sg.main_window()
        bars = hold(win).findChildren(QToolBar) if win is not None else []
        if not bars:
            return None
        bar = hold(bars[0])
        for a in bar.actions():
            w = bar.widgetForAction(a)
            if w is not None and w.objectName() == "toolbarModeButton":
                return hold(w)
        return None

    def check_kernel_toolbar():
        buttons = [hold(b) for b in sg.toolbox_buttons()]
        groupings = [gt.menu_of(b).menuAction().property(PROP_GROUPING) or "" for b in buttons]
        categories = [g for g in groupings if g]
        check(categories == KERNEL_CATEGORIES,
              "the kernel graph's toolbar has one button per kernel category, in order (got %r)" % groupings)
        for button, grouping in zip(buttons, groupings):
            if grouping in KERNEL_CATEGORIES:
                check(not button.icon().isNull(), "the %s button draws an icon" % grouping)
                entries = [a for a in gt.menu_of(button).actions() if not a.isSeparator()]
                _held.extend(entries)
                check(bool(entries) and all(gt.menu_of(a) is None for a in entries),
                      "the %s button lists its node types directly" % grouping)
        button = mode_button()
        if check(button is not None, "the toolbar has the mode button"):
            check(KERNEL_MODE in (button.toolTip() or ""),
                  "the mode button reads %s inside the kernel graph (got %r)" % (KERNEL_MODE, button.toolTip()))
            actions = [a for a in gt.menu_of(button).actions() if not a.isSeparator() and a.isVisible()]
            _held.extend(actions)
            checked = [a.text() for a in actions if a.isChecked()]
            check(checked == [KERNEL_MODE], "the mode menu checks %s alone (got %r)" % (KERNEL_MODE, checked))

    def tab_menu_entries(view):
        """(plug-in ID, loop pair name) of every item the graph's Tab menu lists."""
        popup, line_edit, list_view = yield from sg.open_tab_menu(view)
        require(popup is not None, "Tab opens the menu")
        entries = []
        for item in tabtabtab_natron._plugin.get_items():
            action = item["menuobj"]
            plugin_id = action.property("natronPluginID")
            pair = action.property("natronLoopPair")
            entries.append((plugin_id if isinstance(plugin_id, str) else "", pair if isinstance(pair, str) else ""))
        sg.close_tab_menu(popup)
        yield ("sleep", SETTLE_MS)
        return entries

    def loop_block_rect(view):
        # NodeGraph.scene() raises "already deleted" in this binary; the view lists its items itself.
        try:
            for item in view.items():
                obj = item.toGraphicsObject()
                if obj is not None and obj.objectName() == "LoopBlockItem":
                    return hold(obj).sceneBoundingRect()
        except RuntimeError:
            return None
        return None

    def wedge_tips(view, name):
        try:
            for item in view.items():
                obj = item.toGraphicsObject()
                if obj is not None and obj.objectName() == "LoopBlockItem":
                    return list(hold(obj).property(name) or [])
        except RuntimeError:
            return []
        return []

    def wedges_flow_right(view, begin, end):
        """Whether a wedge points right from begin's right side and one left from end's left side."""
        b, e = node_rect(begin), node_rect(end)
        right = any(p.x() > b.right() and b.top() <= p.y() <= b.bottom() for p in wedge_tips(view, "natronBeginWedgeTips"))
        left = any(p.x() < e.left() and e.top() <= p.y() <= e.bottom() for p in wedge_tips(view, "natronEndWedgeTips"))
        return right and left

    def node_centre(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return QPointF(x + w / 2.0, y + h / 2.0)

    def outlines(view, nodes):
        rect = loop_block_rect(view)
        return rect is not None and not rect.isEmpty() and all(rect.contains(node_centre(n)) for n in nodes)

    def loop_pairs(builder, graph):
        gt.section("loop pairs")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        entries = yield from tab_menu_entries(graph)
        for kind, begin_id, end_id in LOOP_PAIRS:
            listed = [e for e in entries if e[0] == begin_id]
            check(listed == [(begin_id, kind)], "the Tab menu lists %s once, as the pair (got %r)" % (kind, listed))
            check(not any(e[0] == end_id for e in entries), "the Tab menu has no separate %s entry" % end_id)

        created = []
        for kind, begin_id, end_id in LOOP_PAIRS:
            pair = app.createLoopPair(kind, builder)
            require(len(pair) == 2, "createLoopPair(%r) creates a Begin and an End (got %d nodes)" % (kind, len(pair)))
            begin, end = pair
            name = kind + "1"
            check(begin.getPluginID() == begin_id and end.getPluginID() == end_id,
                  "the %s pair is a %s and a %s" % (kind, begin_id, end_id))
            check(begin.getScriptName() == name + "Begin" and end.getScriptName() == name + "End",
                  "the %s pair is named %sBegin and %sEnd (got %s, %s)" % (kind, name, name, begin.getScriptName(), end.getScriptName()))
            check(str(end.getParam("loopName").get()) == name, "the %s End's Loop Name is %s" % (kind, name))
            check(sg.input_source(end, "begin") == begin.getScriptName(), "the %s End reads its Begin" % kind)
            bx, by = begin.getPosition()[0:2]
            ex, ey = end.getPosition()[0:2]
            check(ex > bx + begin.getSize()[0], "the %s End is placed right of its Begin (begin x %r width %r, end x %r)"
                  % (kind, bx, begin.getSize()[0], ex))
            check(abs(ey - by) <= begin.getSize()[1] / 2.0, "the %s End is on its Begin's row (begin y %r, end y %r)"
                  % (kind, by, ey))
            created.append((kind, begin, end))
        yield ("sleep", SETTLE_MS)

        for kind, begin, end in created:
            pg.frame(graph, begin)
            ok = yield ("until", lambda: outlines(graph, (begin, end)), POLL_TIMEOUT_S)
            check(ok, "the node graph outlines the %s pair (outline %r)" % (kind, loop_block_rect(graph)))
            check(wedges_flow_right(graph, begin, end),
                  "the %s Begin's wedge is on its right and the End's on its left (begin tips %r, end tips %r)"
                  % (kind, wedge_tips(graph, "natronBeginWedgeTips"), wedge_tips(graph, "natronEndWedgeTips")))
        for kind, begin, end in created:
            name = pg.full_name(builder, begin)
            check("iteration" in pg.names(graph, "output", name), "the %s Begin shows its iteration output (got %r)"
                  % (kind, pg.names(graph, "output", name)))
            end_name = pg.full_name(builder, end)
            if kind == "ForLoop":
                for knob, default in FOR_BOUNDS:
                    param = end.getParam(knob)
                    check(param is not None and param.get() == default,
                          "the For Loop End has %s, %d by default (got %r)" % (knob, default, param and param.get()))
                    check(begin.getParam(knob) is None, "the For Loop Begin has no %s" % knob)
                check("stopCondition" in pg.names(graph, "input", end_name), "the For Loop End shows its stopCondition port (got %r)"
                      % pg.names(graph, "input", end_name))
            else:
                check("condition" in pg.names(graph, "input", name), "the While Loop Begin shows its condition port (got %r)"
                      % pg.names(graph, "input", name))
                check("condition" in pg.names(graph, "input", end_name), "the While Loop End shows its condition port (got %r)"
                      % pg.names(graph, "input", end_name))
        pg.frame(graph, created[0][1])
        yield ("sleep", SETTLE_MS)
        gt.shot("geo-kernel-graph-loops.png")

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        gt.close_all_panels()

        gt.section("create from the toolbar")
        grid = sg.create(app, "GeoPrimitive", -400, -300)
        grid.getParam("type").setValue(1)
        grid.getParam("gridRows").setValue(GRID)
        grid.getParam("gridColumns").setValue(GRID)
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        ok = yield from sg.focus_graph(root)
        require(ok, "the main window is active")
        app.selectNode(grid, True)
        action = nodes_menu_action(GRAPH)
        require(action is not None, "the toolbar's menus list %s" % GRAPH)
        action.trigger()
        ok = yield ("until", lambda: bool(children(app, GRAPH)), POLL_TIMEOUT_S)
        require(ok, "the toolbar action creates a %s" % GRAPH)
        builder = children(app, GRAPH)[0]
        builder.setPosition(-400, -100)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        if builder.getInput(0) is None:
            require(builder.connectInput(0, grid), "connect the grid to the graph")
        viewer = app.getNode("Viewer1")
        require(viewer.connectInput(0, builder), "view the graph")
        pyviewer = app.getViewer(viewer.getScriptName())
        require(pyviewer is not None, "the viewer has a Python handle")

        ok = yield ("until", lambda: scene_view() is not None and bool(scene_view().property("natronSceneSynced")), POLL_TIMEOUT_S)
        require(ok, "the scene view shows the geometry")
        home = ancestor_of_class(scene_view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab(SPREADSHEET, split), "move the Geometry Spreadsheet panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel_sheet() is not None and panel_sheet().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the Geometry Spreadsheet shows")
        points = sheet_child(QToolButton, SPREADSHEET + "Points")
        if points is not None:
            points.click()

        gt.section("dive in")
        graph = yield from pg.show_builder(app, builder)
        output = only(builder, "kernel_Output")
        inputs = children(builder, "kernel_GraphInput")
        require(len(inputs) == 2, "the graph holds two Input nodes (got %d)" % len(inputs))
        labels = [n.getLabel() for n in inputs]
        require(sorted(labels) == ["Input 0", "Input 1"], "the graph's Inputs are Input 0 and Input 1 (got %r)" % labels)
        context = inputs[labels.index("Input 0")]
        second = inputs[labels.index("Input 1")]
        check(not children(builder, "kernel_Context"), "the graph holds no Context")
        check(not children(builder, "Input"), "the graph holds no stock Input")
        defaults = [context, second, output]
        rects = [node_rect(n) for n in defaults]
        check(all(r.width() > 0 and r.height() > 0 for r in rects), "the default nodes have a size (%r)" % rects)
        for i in range(len(defaults)):
            for j in range(i + 1, len(defaults)):
                check(not rects[i].intersects(rects[j]), "%s and %s do not overlap (%r, %r)"
                      % (defaults[i].getLabel(), defaults[j].getLabel(), rects[i], rects[j]))
        check(rects[0].left() == rects[1].left() and rects[0].bottom() < rects[1].top(),
              "Input 1 sits below Input 0, at the same x (%r, %r)" % (rects[0], rects[1]))
        check(rects[2].top() == rects[0].top(), "the Output is top-aligned with Input 0 (%r, %r)" % (rects[2], rects[0]))
        gap = rects[2].left() - max(rects[0].right(), rects[1].right())
        check(4 * rects[0].width() <= gap <= 6 * rects[0].width(),
              "the Output sits about five node widths right of the Inputs (gap %r, width %r)" % (gap, rects[0].width()))
        gt.shot("geo-kernel-graph-default.png")

        gt.section("tab menus")
        ids = yield from tab_menu_ids(graph)
        others = sorted(i for i in ids if i and not i.startswith(KERNEL_PREFIX) and i not in TAB_UTILITIES)
        check(not others, "the kernel graph's Tab menu lists kernel nodes only (also %r)" % others[:5])
        for wanted in ("kernel_Noise", "kernel_Multiply", "kernel_Parameter", "kernel_Code"):
            check(wanted in ids, "the kernel graph's Tab menu lists %s" % wanted)

        gt.section("toolbar")
        ok = yield ("until", sg.toolbox_settled(lambda n: n >= len(KERNEL_CATEGORIES) + 1), 20.0)
        check(ok, "the toolbar settles on the kernel graph's buttons (%d)" % len(sg.toolbox_buttons()))
        check_kernel_toolbar()
        gt.shot("geo-kernel-graph-toolbar.png")

        material = sg.create(app, sg.BUILDER, 400, -300)
        yield ("sleep", SETTLE_MS)
        material_graph = yield from pg.show_builder(app, material)
        ids = yield from tab_menu_ids(material_graph)
        leaked = sorted(i for i in ids if i.startswith(KERNEL_PREFIX))
        check(not leaked, "a USDMaterialBuilder's Tab menu lists no kernel node (got %r)" % leaked[:5])
        graph = yield from pg.show_builder(app, builder)

        gt.section("build the network")
        top = max(r.bottom() for r in rects) + 100
        noise = sg.create(app, "kernel_Noise", 0, top, builder)
        multiply = sg.create(app, "kernel_Multiply", 0, top + 200, builder)
        parameter = sg.create(app, "kernel_Parameter", -300, top + 200, builder)
        output.setPosition(0, top + 400)
        noise.getParam("signature").set("vector_to_vector")
        multiply.getParam("signature").set("vector_float")
        parameter.getParam("type").set("float")
        parameter.getParam("parameterName").setValue(PARAMETER)
        parameter.getParam("showOnBuilderPanel").set(True)
        yield ("sleep", SETTLE_MS)
        sg.connect(context, "P", noise, "position")
        sg.connect(noise, "value", multiply, "input1")
        require(multiply.showPort("input2"), "show Multiply's input2")
        sg.connect(parameter, "value", multiply, "input2")
        sg.connect(multiply, "product", output, "P")
        check(sg.input_source(output, "P") == multiply.getScriptName(), "Output P reads the Multiply")
        check(sg.input_source(noise, "position") == context.getScriptName(), "the Noise reads Input 0")

        gt.section("panel")
        amp = builder.getParam(PARAMETER)
        require(amp is not None, "the graph's panel has the promoted Parameter %s" % PARAMETER)
        panel = yield from open_panel(builder)
        check(current_page(panel) == "Controls", "the graph's panel opens on its Controls page (got %r)" % current_page(panel))
        # Promoted Parameters are user knobs, so they sit on the User page as on a USDMaterialBuilder.
        require(show_page(panel, "User"), "the graph's panel has a User page")
        ok = yield ("until", lambda: panel_has_label(panel, PARAMETER), POLL_TIMEOUT_S)
        check(ok, "the graph's panel draws a control labelled %s" % PARAMETER)
        require(show_page(panel, "Controls"), "the graph's panel has a Controls page")

        gt.section("generated code")
        ok = yield ("until", lambda: "noise" in str(builder.getParam("generatedCode").get()), POLL_TIMEOUT_S)
        check(ok, "the graph generates code that calls noise")
        check(int(builder.getParam("codeErrorLine").get()) == 0, "the generated code has no error line")

        gt.section("animated parameter")
        for frame, value in AMPLITUDES:
            amp.setValueAtTime(value, frame, 0)
        sheets = {}
        previous = ""
        for frame, value in AMPLITUDES:
            pyviewer.seek(frame)
            ok, sig = yield from sheet_after(previous)
            check(ok, "the spreadsheet shows new numbers at frame %d" % frame)
            sheets[frame] = sig
            previous = sig
        check(len(set(sheets.values())) == len(AMPLITUDES),
              "the rendered points differ from frame to frame (%d distinct of %d)" % (len(set(sheets.values())), len(AMPLITUDES)))
        pyviewer.seek(AMPLITUDES[-1][0])
        yield ("sleep", SETTLE_MS)

        graph = yield from pg.show_builder(app, builder)
        pg.frame(graph, noise)
        yield ("sleep", SETTLE_MS)
        gt.shot("geo-kernel-graph-panel.png")

        gt.section("view code")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the graph's window is active")
        panel = yield from open_panel(builder)
        require(show_page(panel, "Controls"), "the graph's panel shows its Controls page")
        buttons = [hold(b) for b in panel.findChildren(QPushButton) if b.isVisible() and b.text() == "View Code"]
        require(len(buttons) == 1, "the graph's panel has a View Code button (got %d)" % len(buttons))
        buttons[0].click()
        ok = yield ("until", lambda: bool(view_code_dialogs()), POLL_TIMEOUT_S)
        require(ok, "View Code opens a dialog")
        dialog = view_code_dialogs()[0]
        graph = yield from pg.show_builder(app, builder)
        app.selectNode(noise, True)
        ok = yield ("until", lambda: bool(code_state(dialog)[0]), POLL_TIMEOUT_S)
        lines, error_line, line_count = code_state(dialog)
        check(ok, "selecting the Noise highlights lines of the code (got %r)" % lines)
        check(line_count > 0 and all(1 <= n <= line_count for n in lines),
              "the highlighted lines %r lie within the %d lines of code" % (lines, line_count))
        check(lines == sorted(lines), "the highlighted lines ascend")
        check(error_line == 0, "a network that compiles has no error line (got %d)" % error_line)
        yield ("sleep", SETTLE_MS)
        gt.shot("geo-kernel-graph-view-code.png")

        gt.section("type mismatch")
        multiply.getParam("signature").set("int")
        ok = yield ("until", lambda: bool(message_of(multiply)), POLL_TIMEOUT_S)
        check(ok, "the mismatched Multiply shows an error (message %r)" % message_of(multiply)[:80])
        check(not message_of(noise), "the Noise shows no error")
        check(not message_of(output), "the Output shows no error")
        check(bool(message_of(builder)), "the graph reports the error")
        app.selectNode(multiply, True)
        ok = yield ("until", lambda: dialog.property("highlightedLines") is not None, POLL_TIMEOUT_S)
        lines, error_line, line_count = code_state(dialog)
        check(0 <= error_line <= line_count, "View Code's error line lies within the code (got %d of %d)" % (error_line, line_count))
        multiply.getParam("signature").set("vector_float")
        ok = yield ("until", lambda: not message_of(multiply), POLL_TIMEOUT_S)
        check(ok, "the error clears when the types match again")
        ok = yield ("until", lambda: not message_of(builder), POLL_TIMEOUT_S)
        check(ok, "the graph's error clears when the types match again")

        gt.section("compile error")
        snippet = sg.create(app, "kernel_Code", 300, 200, builder)
        snippet.getParam("inputs").setValue("vector v")
        snippet.getParam("outputs").setValue("vector r")
        snippet.getParam("code").setValue("r = v;")
        yield ("sleep", SETTLE_MS)
        sg.connect(multiply, "product", snippet, "v")
        # connectInput refuses an input that is already connected, and P reads the Multiply.
        output.disconnectInput(sg.input_index(output, "P"))
        sg.connect(snippet, "r", output, "P")
        ok = yield ("until", lambda: not message_of(builder), POLL_TIMEOUT_S)
        check(ok, "the network with a Code node compiles")
        snippet.getParam("code").setValue("r = ;")
        ok = yield ("until", lambda: bool(message_of(snippet)), POLL_TIMEOUT_S)
        check(ok, "the Code node with a syntax error shows an error (message %r)" % message_of(snippet)[:80])
        app.selectNode(snippet, True)
        ok = yield ("until", lambda: code_state(dialog)[1] > 0 and bool(code_state(dialog)[0]), POLL_TIMEOUT_S)
        lines, error_line, line_count = code_state(dialog)
        check(ok, "View Code marks an error line and the Code node's lines (error %d, lines %r)" % (error_line, lines))
        check(1 <= error_line <= line_count, "the error line %d lies within the %d lines of code" % (error_line, line_count))
        check(error_line in lines, "the error line is one of the Code node's lines (%d in %r)" % (error_line, lines))
        check(int(builder.getParam("codeErrorLine").get()) == error_line, "the graph's codeErrorLine matches the dialog")

        graph = yield from pg.show_builder(app, builder)
        yield from loop_pairs(builder, graph)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
