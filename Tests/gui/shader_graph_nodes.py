"""A GUI test that shader nodes inside a USDMaterialBuilder are drawn as port lists. It is driven
by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m351-gui/nodes GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_graph_nodes.py <AppImage or build/fast/App/Natron>'

The script creates a builder, shows its graph, and creates a Principled BSDF and a
DwaBaseMaterial in it. For each shader node, the port items in the scene must match its ports
(shown and port-only) and its manifest outputs, one item each. A screenshot is taken per node.

Then, on the BSDF:
- title: a long label is elided with "..." inside the header, the full label in the tool tip, at
  three zoom levels; a short label is drawn whole, and renaming back to it shrinks the node;
- label: setting the node's label knob shows it, wrapped to the node's width, between the header
  and the first port, with the ports moved down by its height and the node no wider; clearing it
  hides it and puts the ports and the node's height back; a screenshot of the labelled node;
- typography: the title, the label (even one whose font tag asks for another face, size and
  bold) and the body's port names and summaries report one font, the application's; the label
  section's fill differs from the body's;
- selection: the selection outline hugs the body's edge with every port inside it;
  screenshots at 1x and zoomed out (run the script on an earlier build for the "before" shots:
  it takes them before checking);
- cursor: hovering an input port shows the crosshair, the node's body the open hand;
- port order: the input ports are drawn in manifest attribute order through show, hide and show
  again, whatever order the inputs are in.

Port items carry their side, port name and node's fully qualified name in data() keys 0, 1 and 2.
The title, label and body carry QFont.toString() of their text's font in key 4; the body carries
its fill colour and the label section's in keys 5 and 6; the title carries its text colour in key 7
and the label the gap below its section in key 8.
Scene items are read through the graph's scene() and are never walked up with parentItem().
"""
import json
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
MAX_PANES = 40
BUILDER = "USDMaterialBuilder"
SHADERS = (("cycles_principled_bsdf", "cycles.json", 0, 0), ("DwaBaseMaterial", "moonray.json", 500, 0))
LONG_LABEL = "Principled_BSDF_with_a_name_much_longer_than_any_header_could_hold"
SHORT_LABEL = "Skin"
ZOOMS = (1.0, 0.5, 2.0)
SELECTION_ZOOMS = (1.0, 0.4)
PORT_RADIUS = 5.0
DIAMOND_REACH = PORT_RADIUS * 1.3
SHOWN_PORT = "diffuse_roughness"
LABEL_KNOB = "label"
NODE_LABEL = "Skin shader for the hero character, wrapped across more than one line of the node"
STYLED_LABEL = ('<font size="14" color="#ff8800" face="DejaVu Serif"><b>' + NODE_LABEL + '</b></font>')

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QFocusEvent, QFont, QFontMetricsF, QMouseEvent
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    MANIFESTS = os.path.join(gt.ROOT, "Engine", "Nodes", "Scene", "Shaders", "manifest")

    def manifest_outputs(plugin_id, manifest):
        with open(os.path.join(MANIFESTS, manifest)) as f:
            nodes = json.load(f)["nodes"]
        for node in nodes:
            if node["id"] == plugin_id:
                return [o["name"] for o in node.get("outputs", [])]
        return None

    def create(plugin_id, x, y, group=None):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, group, props)
        gt.require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def graph_of(group):
        found = [g for g in gt.widgets_of("NodeGraph") if g.objectName() == group.getLabel()]
        return found[-1] if found else None

    def show_graph_tab(label):
        for i in range(1, MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    pane.setCurrentIndex(t)
                    QApplication.processEvents()
                    return True
        return False

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
        return graphs[0] if graphs else None

    def open_graph(group):
        """Shows group's graph tab, diving into the group from the root graph (Shift+double-click)
        when it has none: a group made without a focused graph, or loaded from a project, gets its
        graph without a tab."""
        if show_graph_tab(group.getLabel()):
            return True
        root = root_graph()
        if root is None:
            return False
        # The dive-in appends the tab to the pane of the last focused graph.
        QApplication.sendEvent(root, QFocusEvent(QEvent.FocusIn, Qt.OtherFocusReason))
        x, y = group.getPosition()[0:2]
        w, h = group.getSize()[0:2]
        centre = QPointF(x + w / 2.0, y + h / 2.0)
        root.centerOn(centre)
        QApplication.processEvents()
        pos = QPointF(root.mapFromScene(centre))
        event = QMouseEvent(QEvent.MouseButtonDblClick, pos, root.viewport().mapToGlobal(pos), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(root.viewport(), event)
        QApplication.processEvents()
        return show_graph_tab(group.getLabel())

    def port_items(graph, node_name):
        """{"input": [names], "output": [names]} of the visible port items of node_name."""
        found = {"input": [], "output": []}
        for item in graph.scene().items():
            side = item.data(0)
            if side not in found or item.data(2) != node_name or not item.isVisible():
                continue
            found[side].append(item.data(1))
        return found

    def manifest_attributes(plugin_id, manifest):
        with open(os.path.join(MANIFESTS, manifest)) as f:
            nodes = json.load(f)["nodes"]
        for node in nodes:
            if node["id"] == plugin_id:
                return [a["name"] for a in node.get("attributes", [])]
        return None

    def items_of(graph, side, node_name):
        return [item for item in graph.scene().items()
                if item.data(0) == side and item.data(2) == node_name]

    def drawn_input_order(graph, node_name):
        """The input port names of node_name, top to bottom as drawn."""
        found = [item for item in items_of(graph, "input", node_name) if item.isVisible()]
        found.sort(key=lambda item: item.scenePos().y())
        return [item.data(1) for item in found]

    def node_rect(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def set_zoom(graph, zoom):
        graph.resetTransform()
        graph.scale(zoom, zoom)
        QApplication.processEvents()

    def hover(graph, scene_pos):
        """Moves the mouse over scene_pos with no button down and returns the graph's cursor."""
        pos = QPointF(graph.mapFromScene(scene_pos))
        event = QMouseEvent(QEvent.MouseMove, pos, graph.viewport().mapToGlobal(pos), Qt.NoButton, Qt.NoButton, Qt.NoModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()
        return graph.cursor().shape()

    def header_bottom(graph, node_name):
        """The scene y the node's header ends at: half a row above its first input row."""
        ys = sorted(item.scenePos().y() for item in items_of(graph, "input", node_name) if item.isVisible())
        if len(ys) < 2:
            return None
        return ys[0] - (ys[1] - ys[0]) / 2.0

    def check_title(graph, node, parent_name, label, zoom):
        check(node.setScriptName(label), "zoom %g: renamed the node to %r" % (zoom, label))
        QApplication.processEvents()
        name = "%s.%s" % (parent_name, node.getScriptName())
        titles = items_of(graph, "title", name)
        if not check(len(titles) == 1, "zoom %g: the node has one title item" % zoom):
            return None
        title = titles[0]
        x, y, w, h = node_rect(node)
        bottom = header_bottom(graph, name)
        r = title.sceneBoundingRect()
        text = title.data(1)
        check(bottom is not None and r.left() >= x and r.right() <= x + w and r.top() >= y and r.bottom() <= bottom + 0.5,
              "zoom %g: the title %r stays inside the header (title %r, node %r, header bottom %r)"
              % (zoom, label, (r.left(), r.top(), r.width(), r.height()), (x, y, w, h), bottom))
        check(title.toolTip() == label, "zoom %g: the tool tip is the full label (got %r)" % (zoom, title.toolTip()))
        return text

    def first_port_top(graph, node_name):
        """The top of a port in the first row as drawn, which a group row may hold; a port item's
        bounds also hold its halo."""
        ys = input_port_ys(graph, node_name)
        return ys[0] - DIAMOND_REACH if ys else None

    def input_port_ys(graph, node_name):
        """The centres of the left-hand rows, ports and group rows alike, top to bottom."""
        return sorted(item.scenePos().y() for side in ("input", "group")
                      for item in items_of(graph, side, node_name) if item.isVisible())

    def layout_pages(plugin_id, manifest):
        """{attribute name: index of its knob page}; an attribute no page lists sorts last."""
        path = os.path.join(MANIFESTS, manifest.replace(".json", "_layout.json"))
        if not os.path.exists(path):
            return {}
        with open(path) as f:
            entry = json.load(f)["nodes"].get(plugin_id, {})
        found = {}
        for index, group in enumerate(entry.get("groups", [])):
            for name in group.get("attributes", []):
                found.setdefault(name, index)
        return found

    def visible_labels(graph, node_name):
        return [item for item in items_of(graph, "label", node_name) if item.isVisible()]

    def font_key(font_string):
        font = QFont()
        font.fromString(font_string)
        return (font.family(), font.pointSizeF(), font.weight(), font.italic())

    def check_fonts(graph, node_name, what):
        """Every text item of node_name reports the application's font."""
        expected = font_key(QApplication.font().toString())
        texts = [item for side in ("title", "label", "body") for item in items_of(graph, side, node_name)]
        if not check(len(texts) >= 3, "%s: the title, label and body report their font" % what):
            return
        fonts = dict((item.data(0), font_key(item.data(4) or "")) for item in texts)
        report("NOTE %s fonts %r, application %r" % (what, fonts, expected))
        check(all(f == expected for f in fonts.values()),
              "%s: every text on the node is in the application's font (%r, application %r)" % (what, fonts, expected))

    def frame(graph, node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        graph.centerOn(x + w / 2.0, y + h / 2.0)
        QApplication.processEvents()

    def main():
        gt.section("builder")
        builder = create(BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        gt.require(open_graph(builder), "the builder's graph has a tab")
        ok = yield ("until", lambda: graph_of(builder) is not None and graph_of(builder).isVisible(), 10.0)
        gt.require(ok, "the builder's graph is shown")

        shaders = []
        for plugin_id, manifest, x, y in SHADERS:
            shaders.append((create(plugin_id, x, y, builder), plugin_id, manifest))
        yield ("sleep", SETTLE_MS)

        for node, plugin_id, manifest in shaders:
            gt.section(plugin_id)
            graph = graph_of(builder)
            gt.require(graph is not None, "the builder's graph is still up")
            name = "%s.%s" % (builder.getScriptName(), node.getScriptName())
            ports = list(node.getPorts())
            outputs = manifest_outputs(plugin_id, manifest)
            gt.require(outputs is not None, "%s is in %s" % (plugin_id, manifest))
            items = port_items(graph, name)
            report("NOTE %s ports %r outputs %r" % (plugin_id, ports, outputs))
            check(len(ports) > 0, "%s has ports" % plugin_id)
            check(sorted(items["input"]) == sorted(ports),
                  "%s draws one input port per shown or port-only port (%d drawn, %d ports)"
                  % (plugin_id, len(items["input"]), len(ports)))
            check(sorted(items["output"]) == sorted(outputs),
                  "%s draws one output port per output (drawn %r)" % (plugin_id, items["output"]))
            for i in range(node.getMaxInputCount()):
                check(node.getInputLabel(i) == ports[i] if i < len(ports) else False,
                      "%s input %d is the port %r" % (plugin_id, i, ports[i] if i < len(ports) else None))
            frame(graph, node)
            yield ("sleep", SETTLE_MS)
            gt.shot("shader_graph_nodes_%s.png" % plugin_id)

        graph = graph_of(builder)
        bsdf, bsdf_id, bsdf_manifest = shaders[0]
        bsdf_name = "%s.%s" % (builder.getScriptName(), bsdf.getScriptName())
        original_name = bsdf.getScriptName()

        gt.section("title")
        for zoom in ZOOMS:
            set_zoom(graph, zoom)
            frame(graph, bsdf)
            text = check_title(graph, bsdf, builder.getScriptName(), LONG_LABEL, zoom)
            yield ("sleep", SETTLE_MS)
            gt.shot("shader_graph_nodes_long_title_%g.png" % zoom)
            if text is not None:
                check(text.endswith("\u2026") and len(text) < len(LONG_LABEL),
                      "zoom %g: the long label is elided (drawn %r)" % (zoom, text))
        set_zoom(graph, 1.0)
        long_width = node_rect(bsdf)[2]
        text = check_title(graph, bsdf, builder.getScriptName(), SHORT_LABEL, 1.0)
        check(text == SHORT_LABEL, "a short label is drawn whole (drawn %r)" % text)
        check(node_rect(bsdf)[2] <= long_width, "renaming to a short label does not widen the node")
        bsdf.setScriptName(original_name)
        QApplication.processEvents()

        gt.section("label")
        set_zoom(graph, 1.0)
        label_knob = bsdf.getParam(LABEL_KNOB)
        gt.require(label_knob is not None, "the BSDF has a %s knob" % LABEL_KNOB)
        titles = items_of(graph, "title", bsdf_name)
        gt.require(len(titles) == 1, "the BSDF has one title item")
        check(not visible_labels(graph, bsdf_name), "an unlabelled node shows no label")
        bare_ys = input_port_ys(graph, bsdf_name)
        bare_x, bare_y, bare_w, bare_h = node_rect(bsdf)
        label_knob.setValue(NODE_LABEL)
        QApplication.processEvents()
        labels = visible_labels(graph, bsdf_name)
        if check(len(labels) == 1, "setting the label shows one label item"):
            label = labels[0]
            r = label.sceneBoundingRect()
            header_bottom_y = titles[0].sceneBoundingRect().bottom()
            port_top = first_port_top(graph, bsdf_name)
            x, y, w, h = node_rect(bsdf)
            report("NOTE label rect %r, header bottom %r, first port top %r, node %r"
                   % ((r.left(), r.top(), r.width(), r.height()), header_bottom_y, port_top, (x, y, w, h)))
            check(label.data(1) == NODE_LABEL, "the label item holds the label's text (got %r)" % label.data(1))
            check(r.top() >= header_bottom_y - 0.5, "the label starts under the header")
            check(port_top is not None and r.bottom() <= port_top + 0.5, "the label ends above the first port")
            check(r.left() >= x and r.right() <= x + w, "the label stays inside the node's width")
            check(w == bare_w, "the label does not widen the node (%r -> %r)" % (bare_w, w))
            line = QFontMetricsF(QApplication.font()).lineSpacing()
            check(r.height() > 2 * line, "the long label wraps onto more than one line (height %.1f, line %.1f)" % (r.height(), line))
            gap = float(label.data(8) or 0)
            check(gap > 0, "the label reports a gap below its section (got %r)" % label.data(8))
            doc = label.document()
            last_block = doc.lastBlock()
            last_line = last_block.layout().lineAt(last_block.layout().lineCount() - 1)
            inner_bottom = r.bottom() - (r.top() + last_block.layout().position().y() + last_line.rect().bottom())
            check(abs(inner_bottom - gap) <= 1.0,
                  "the label's inner bottom margin %.1f is the gap it reports (%.1f)" % (inner_bottom, gap))
            visible_gap = port_top - r.bottom() if port_top is not None else None
            check(visible_gap is not None and abs(visible_gap - inner_bottom) <= 1.0,
                  "the space under the label section (%r) equals the space under the label's last line (%.1f)" % (visible_gap, inner_bottom))
            ys = input_port_ys(graph, bsdf_name)
            moved = [b - a for a, b in zip(bare_ys, ys)]
            check(len(ys) == len(bare_ys) and all(abs(d - moved[0]) < 0.5 for d in moved),
                  "the ports all move down by the same amount (moved %r)" % (moved,))
            check(bool(moved) and abs((h - bare_h) - moved[0]) <= 1.0,
                  "the node grows by as much as its ports move (%r -> %r, ports moved %r)" % (bare_h, h, moved))
        check_fonts(graph, bsdf_name, "plain label")
        plain_title_color = titles[0].data(7)
        check(bool(plain_title_color), "the title reports its text colour (got %r)" % plain_title_color)
        bodies = items_of(graph, "body", bsdf_name)
        if check(len(bodies) == 1, "the BSDF has one body item"):
            body_fill, label_fill = bodies[0].data(5), bodies[0].data(6)
            check(bool(body_fill) and bool(label_fill) and body_fill != label_fill,
                  "the label section's fill %r differs from the body's %r" % (label_fill, body_fill))
        frame(graph, bsdf)
        yield ("sleep", SETTLE_MS)
        gt.shot("shader_graph_nodes_label.png")
        label_knob.setValue(STYLED_LABEL)
        QApplication.processEvents()
        styled = visible_labels(graph, bsdf_name)
        if check(len(styled) == 1, "a label with a font tag shows one label item"):
            check(styled[0].data(1) == NODE_LABEL, "the styled label holds the label's text (got %r)" % styled[0].data(1))
        check_fonts(graph, bsdf_name, "styled label")
        check(titles[0].data(7) == plain_title_color,
              "a label's font colour does not change the title's colour (%r -> %r)" % (plain_title_color, titles[0].data(7)))
        yield ("sleep", SETTLE_MS)
        gt.shot("shader_graph_nodes_label_styled.png")
        label_knob.setValue("")
        QApplication.processEvents()
        check(not visible_labels(graph, bsdf_name), "clearing the label hides it")
        check(input_port_ys(graph, bsdf_name) == bare_ys, "clearing the label puts the ports back")
        check(node_rect(bsdf)[3] == bare_h, "clearing the label puts the node's height back")

        gt.section("selection")
        app.selectNode(bsdf, True)
        frame(graph, bsdf)
        yield ("sleep", SETTLE_MS)
        for zoom in SELECTION_ZOOMS:
            set_zoom(graph, zoom)
            frame(graph, bsdf)
            yield ("sleep", SETTLE_MS)
            gt.shot("shader_graph_nodes_selected_%g.png" % zoom)
        set_zoom(graph, 1.0)
        outlines = [item for item in items_of(graph, "selection", bsdf_name) if item.isVisible()]
        if check(len(outlines) == 1, "the selected node shows one selection outline"):
            ports = items_of(graph, "input", bsdf_name) + items_of(graph, "output", bsdf_name)
            xs = [item.scenePos().x() for item in ports]
            x, y, w, h = node_rect(bsdf)
            check(bool(xs) and min(xs) > x and max(xs) < x + w,
                  "the ports sit inside the body the outline hugs (body x %.1f..%.1f, ports x %.1f..%.1f)"
                  % (x, x + w, min(xs) if xs else 0, max(xs) if xs else 0))
        app.clearSelection(builder)
        QApplication.processEvents()
        check(not any(item.isVisible() for item in items_of(graph, "selection", bsdf_name)),
              "deselecting hides the outline")

        gt.section("cursor")
        frame(graph, bsdf)
        inputs = items_of(graph, "input", bsdf_name)
        if check(bool(inputs), "the BSDF has input ports to hover"):
            shape = hover(graph, inputs[0].scenePos())
            check(shape == Qt.CrossCursor, "the cursor over a port is the crosshair (got %r)" % shape)
            x, y, w, h = node_rect(bsdf)
            shape = hover(graph, QPointF(x + w / 2.0, y + h / 2.0))
            check(shape == Qt.OpenHandCursor, "the cursor over the node's body is the open hand (got %r)" % shape)

        gt.section("port order")
        schema = manifest_attributes(bsdf_id, bsdf_manifest)
        gt.require(schema is not None, "%s is in %s" % (bsdf_id, bsdf_manifest))

        pages = layout_pages(bsdf_id, bsdf_manifest)

        # Ports are grouped by knob page, pages in their order, attributes in theirs within one.
        def in_schema_order(order):
            return order == sorted(order, key=lambda name: (pages.get(name, len(pages)), schema.index(name)))

        first = drawn_input_order(graph, bsdf_name)
        check(in_schema_order(first), "the default ports are drawn in page, then attribute order (%r)" % first)
        gt.require(SHOWN_PORT not in list(bsdf.getPorts()), "%s starts hidden" % SHOWN_PORT)
        gt.require(bsdf.showPort(SHOWN_PORT), "show %s" % SHOWN_PORT)
        QApplication.processEvents()
        shown = drawn_input_order(graph, bsdf_name)
        check(in_schema_order(shown), "after showing %s the ports are drawn in page, then attribute order (%r)" % (SHOWN_PORT, shown))
        gt.require(bsdf.hidePort(SHOWN_PORT), "hide %s" % SHOWN_PORT)
        QApplication.processEvents()
        check(drawn_input_order(graph, bsdf_name) == first, "hiding %s restores the first order" % SHOWN_PORT)
        gt.require(bsdf.showPort(SHOWN_PORT), "show %s again" % SHOWN_PORT)
        QApplication.processEvents()
        check(drawn_input_order(graph, bsdf_name) == shown, "showing %s again draws the same order" % SHOWN_PORT)
        default = next((port for port in first if bsdf.hidePort(port)), None)
        gt.require(default is not None, "one of the default ports can be hidden")
        gt.require(bsdf.showPort(default), "show %s again" % default)
        QApplication.processEvents()
        report("NOTE input order after re-showing %s: %r" % (default, list(bsdf.getPorts())))
        check(drawn_input_order(graph, bsdf_name) == shown,
              "re-showing %s keeps the drawn order although it is now the last input" % default)
        frame(graph, bsdf)
        yield ("sleep", SETTLE_MS)
        gt.shot("shader_graph_nodes_port_order.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(main())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
