"""Pipe input labels: the labels of unconnected input arrows and of connected pipes, in the classic,
vertical and ports node styles.

Unconnected inputs: a Merge with no inputs connected (A, A2, B and Mask dangle), a second Merge whose
A is connected (B, A2 and Mask dangle) and a Blur (Source and Mask dangle), each shot with no node
selected and with the nodes selected. In the classic style it checks, for every node: every
unconnected input's label is shown and drawn, on a plate, past its arrow's free end; no two of a
node's labels overlap; no label covers its own arrow or its node's body; and the text stands out
from its backdrop. A Merge whose Hide Inputs is on and that is moved while unselected shows no
labels, then the same checks pass once it is selected. The vertical style draws no arrow for an
unconnected input, and so no label: hovering its connector names it beside the connector instead,
unless the Vertical Input Names preference is Always, which shows every unconnected input's name
past its connector, clear of the others and of the body, and hovering adds no second copy. A ports
node lists its inputs on its body, in rows that do not overlap, and draws no arrows either.

Connected pipes: a Merge fed from above and from the side and a Blur under it in the classic and
vertical styles, and two shader nodes joined by a pipe in a USD Material Builder for the ports
style. For each style it checks that every connected label is shown, centred on the middle of its
pipe as drawn (the halfway point by length on a curve), on a plate;
the label of a pipe shorter than it is hidden, and at the graph's low level of detail labels are
not drawn. The preferences are restored at the end.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    NATRON_GUI_TEST_OUT=build/m653/out Tests/gui/run-gui-test.sh Tests/gui/m653_pipe_labels.py build/fast/App/Natron
Shots (one node graph viewport each): m653-dangling-<style>-<selected|unselected>.png and
m653-connected-<style>.png for the styles classic, vertical and ports, m653-vertical-names-always.png
and m653-hide-inputs-selected.png.

Labels are read through the NodeGraph's edgeLabelGeometry and edgeGeometry test hooks.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 5.0
WATCHDOG_S = 280
SETTLE_MS = 400
# A port item's bounding rect is a hit area wider than its row, so rows are compared by anchor pitch against the text height.
PORT_ROW_MIN_PITCH = 14.0
NAMES_PREF = "verticalInputNames"
NAMES_LABEL = "Vertical Input Names"
NAMES_OPTIONS = ["always", "hover"]
NAMES_ALWAYS = 0
NAMES_HOVER = 1
REMOVED_PREFS = ("pipeLabelPlacement", "pipeLabelPlate", "pipeLabelAlongPipe", "pipeLabelBackdrop")
STYLE_PREF = "imageNodeStyle"
STYLE_CLASSIC = 0
STYLE_VERTICAL = 1
# A pixel this far (summed over the channels) from the colour that fills a region is ink.
INK_DISTANCE = 60
# Below NATRON_NODEGRAPH_LOW_DETAIL_TEXT_HEIGHT_PX (4) over the font height, the graph is at its low
# level of detail.
LOW_DETAIL_ZOOM = 0.15
# How far from its backdrop's colour towards its text colour a pixel must be to count as text: at
# zoom 0.5 a one-letter label's glyph is antialiased down to a few pixels, none near the text colour.
TEXT_FRACTION = 0.5
# The least WCAG contrast ratio between a label's text and its backdrop.
MIN_CONTRAST = 3.0
CENTRE_TOLERANCE = 1.5
HIDDEN_AT = (1300, 300)
HIDDEN_MOVED_TO = (1300, 650)
# Scene gap between the short pipe's two nodes, under the width of the word "Source".
SHORT_GAP = 14.0
TEXTURE = "cycles_image_texture"
BSDF = "cycles_principled_bsdf"
MATH = "cycles_math"

try:
    import faulthandler

    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent, QPainterPath
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    settings = NatronEngine.natron.getSettings()
    _saved_prefs = {}
    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    # Looked up afresh after every event pass: a child wrapper does not survive processEvents().
    def root_graph():
        return sg.root_graph()

    def create(plugin_id, x, y, group=None):
        return sg.create(app, plugin_id, x, y, group)

    def set_pref(name, value):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        if name not in _saved_prefs:
            _saved_prefs[name] = p.getValue()
        p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def restore_prefs():
        for name, value in _saved_prefs.items():
            p = settings.getParam(name)
            if p is not None:
                p.setValue(value)
        settings.saveSettings()
        QApplication.processEvents()

    def input_index(node, label):
        index = sg.input_index(node, label)
        labels = [str(node.getInputLabel(i)) for i in range(node.getMaxInputCount())]
        require(index >= 0, "%s has an input labelled %s" % (node.getScriptName(), label), "inputs %r" % labels)
        return index

    def hook(graph, method, node, input_nb):
        return QMetaObject.invokeMethod(graph, method, Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                        Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))

    def rect_of(points):
        return (min(p[0] for p in points), min(p[1] for p in points), max(p[0] for p in points), max(p[1] for p in points))

    def label_of(graph, node, input_nb):
        """The input label as laid out, as a dict, or None."""
        got = hook(graph, "edgeLabelGeometry", node, input_nb)
        if not got:
            return None
        corners = [(got[i], got[i + 1]) for i in range(10, 18, 2)]
        plate = [(got[i], got[i + 1]) for i in range(18, 26, 2)] if len(got) >= 26 else []
        text = rect_of(corners)
        if plate:
            box = rect_of(plate)
        else:
            box = text
        return {"visible": bool(got[0]), "text": str(got[1]), "backdropColour": str(got[2]),
                "textColour": str(got[3]), "p1": (got[4], got[5]), "p2": (got[6], got[7]), "pen": float(got[8]),
                "unconnected": bool(got[9]), "corners": corners, "plate": plate, "box": box}

    def pipe_middle(graph, node, input_nb):
        """The halfway point by length of the input's pipe as drawn, None when it is not a pipe."""
        got = hook(graph, "edgeGeometry", node, input_nb)
        if not got or not bool(got[0]):
            return None
        elements = [(int(got[i]), got[i + 1], got[i + 2]) for i in range(4, len(got) - 2, 3)]
        path = QPainterPath()
        i = 0
        while i < len(elements):
            kind, x, y = elements[i]
            if kind == 0:
                path.moveTo(x, y)
            elif kind == 1:
                path.lineTo(x, y)
            elif kind == 2 and i + 2 < len(elements):
                path.cubicTo(QPointF(x, y), QPointF(elements[i + 1][1], elements[i + 1][2]),
                             QPointF(elements[i + 2][1], elements[i + 2][2]))
                i += 2
            i += 1
        p = path.pointAtPercent(path.percentAtLength(path.length() / 2.0))
        return (p.x(), p.y())

    def overlap(a, b):
        return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]

    def body_of(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return (x, y, x + w, y + h)

    def box_clear_of_segment(box, p1, p2, margin):
        grown = (box[0] - margin, box[1] - margin, box[2] + margin, box[3] + margin)
        for i in range(201):
            t = i / 200.0
            x, y = p1[0] + (p2[0] - p1[0]) * t, p1[1] + (p2[1] - p1[1]) * t
            if grown[0] < x < grown[2] and grown[1] < y < grown[3]:
                return False
        return True

    def past_tip(lab):
        """How far the label's box starts past its arrow's free end, along the arrow, and how far the
        centre of its text lies off the arrow's line."""
        p1, p2 = lab["p1"], lab["p2"]
        length = math.hypot(p2[0] - p1[0], p2[1] - p1[1])
        if length == 0.0:
            return (-1.0, float("inf"))
        tx, ty = (p2[0] - p1[0]) / length, (p2[1] - p1[1]) / length
        box = lab["box"]
        ahead = min((x - p2[0]) * tx + (y - p2[1]) * ty for x in (box[0], box[2]) for y in (box[1], box[3]))
        text = rect_of(lab["corners"])
        cx, cy = (text[0] + text[2]) / 2.0, (text[1] + text[3]) / 2.0
        return (ahead, abs((cx - p2[0]) * ty - (cy - p2[1]) * tx))

    def rgb(name):
        return tuple(int(name[i:i + 2], 16) for i in (1, 3, 5))

    def luminance(name):
        def channel(c):
            c = c / 255.0
            return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
        r, g, b = (channel(c) for c in rgb(name))
        return 0.2126 * r + 0.7152 * g + 0.0722 * b

    def contrast(a, b):
        la, lb = luminance(a), luminance(b)
        return (max(la, lb) + 0.05) / (min(la, lb) + 0.05)

    def text_pixels(graph, lab):
        """The viewport pixels inside the label's text drawn nearer its text colour than its backdrop."""
        image = graph.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        pts = [graph.mapFromScene(QPointF(v[0], v[1])) for v in lab["corners"]]
        x0, x1 = int(min(p.x() for p in pts) * ratio), int(max(p.x() for p in pts) * ratio) + 1
        y0, y1 = int(min(p.y() for p in pts) * ratio), int(max(p.y() for p in pts) * ratio) + 1
        colour = rgb(lab["textColour"])
        behind = rgb(lab["backdropColour"]) if lab["backdropColour"] else tuple(255 - v for v in colour)
        span = [t - b for t, b in zip(colour, behind)]
        span_sq = float(sum(v * v for v in span)) or 1.0
        count = 0
        for x in range(max(0, x0), min(image.width(), x1 + 1)):
            for y in range(max(0, y0), min(image.height(), y1 + 1)):
                c = image.pixelColor(x, y)
                moved = sum((v - b) * d for v, b, d in zip((c.red(), c.green(), c.blue()), behind, span)) / span_sq
                if moved >= TEXT_FRACTION:
                    count += 1
        return count

    def decoration_rects(graph, node):
        """The node's decoration rects as {name: (shown, x0, y0, x1, y1)} in scene coordinates."""
        got = QMetaObject.invokeMethod(graph, "nodeDecorationRects", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return {str(r[0]): (bool(r[1]), r[2], r[3], r[2] + r[4], r[3] + r[5]) for r in got}

    def ink_pixels(graph, box):
        """The viewport pixels within the scene box (less a margin for a plate's rounded edge) that
        differ from the colour filling most of it."""
        image = graph.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        a = graph.mapFromScene(QPointF(box[0], box[1]))
        b = graph.mapFromScene(QPointF(box[2], box[3]))
        x0, x1 = int(a.x() * ratio) + 4, int(b.x() * ratio) - 4
        y0, y1 = int(a.y() * ratio) + 4, int(b.y() * ratio) - 4
        pixels = [image.pixelColor(x, y) for x in range(max(0, x0), min(image.width(), x1 + 1))
                  for y in range(max(0, y0), min(image.height(), y1 + 1))]
        if not pixels:
            return 0
        counts = {}
        for c in pixels:
            counts[c.rgb()] = counts.get(c.rgb(), 0) + 1
        fill = max(counts, key=counts.get)
        fr, fg, fb = (fill >> 16) & 255, (fill >> 8) & 255, fill & 255
        return sum(1 for c in pixels if abs(c.red() - fr) + abs(c.green() - fg) + abs(c.blue() - fb) > INK_DISTANCE)

    def on_screen(graph, lab):
        vp = graph.viewport().rect()
        pts = [graph.mapFromScene(QPointF(v[0], v[1])) for v in lab["corners"]]
        return all(vp.contains(p) for p in pts)

    def show(graph, nodes, zoom):
        xs, ys = [], []
        for n in nodes:
            box = body_of(n)
            xs += [box[0], box[2]]
            ys += [box[1], box[3]]
        graph.resetTransform()
        graph.scale(zoom, zoom)
        graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
        QApplication.processEvents()

    def shoot(graph, name):
        vp = graph.viewport()
        origin = vp.mapToGlobal(vp.rect().topLeft())
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), vp.width(), vp.height())
        path = os.path.join(gt.OUT, name)
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def select(nodes, selected):
        app.clearSelection()
        if selected:
            for n in nodes:
                app.selectNode(n, False)
        QApplication.processEvents()

    def style_of(graph, node):
        got = QMetaObject.invokeMethod(graph, "nodeItemState", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return str(got[0]) if got else None

    def dangling_labels(graph, node):
        out = []
        for i in range(node.getMaxInputCount()):
            if node.getInput(i) is not None:
                continue
            lab = label_of(graph, node, i)
            if lab is not None and lab["unconnected"] and lab["visible"]:
                out.append(lab)
        return out

    def check_dangling(graph, node, expected, case):
        name = node.getScriptName()
        labels = dangling_labels(graph, node)
        texts = sorted(lab["text"] for lab in labels)
        check(texts == sorted(expected), "%s: %s shows the labels %r of its unconnected inputs (got %r)"
              % (case, name, sorted(expected), texts))
        body = body_of(node)
        for i, lab in enumerate(labels):
            what = "%s: %s.%s" % (case, name, lab["text"])
            check(not overlap(lab["box"], body), "%s is clear of its node's body (%r, body %r)" % (what, lab["box"], body))
            check(box_clear_of_segment(lab["box"], lab["p1"], lab["p2"], lab["pen"] / 2.0),
                  "%s is clear of its arrow (%r, arrow %r to %r)" % (what, lab["box"], lab["p1"], lab["p2"]))
            check(bool(lab["plate"]) and bool(lab["backdropColour"]), "%s has a plate" % what)
            ahead, off = past_tip(lab)
            check(ahead >= -CENTRE_TOLERANCE and off <= CENTRE_TOLERANCE,
                  "%s lies past its arrow's free end, on the arrow's line (%.2f past, %.2f off; box %r, arrow %r to %r)"
                  % (what, ahead, off, lab["box"], lab["p1"], lab["p2"]))
            if lab["backdropColour"]:
                ratio = contrast(lab["textColour"], lab["backdropColour"])
                check(ratio >= MIN_CONTRAST, "%s's text stands out from its backdrop (%s on %s, contrast %.2f)"
                      % (what, lab["textColour"], lab["backdropColour"], ratio))
            if check(on_screen(graph, lab), "%s lies inside the viewport (%r)" % (what, lab["corners"])):
                drawn = text_pixels(graph, lab)
                check(drawn > 0, "%s is drawn (%d text pixels)" % (what, drawn))
            for other in labels[i + 1:]:
                check(not overlap(lab["box"], other["box"]), "%s and %s do not overlap (%r, %r)"
                      % (what, other["text"], lab["box"], other["box"]))

    def hover(graph, scene_pos):
        pos = QPointF(graph.mapFromScene(scene_pos))
        QApplication.sendEvent(graph.viewport(), QMouseEvent(QEvent.MouseMove, pos, graph.viewport().mapToGlobal(pos),
                                                             Qt.NoButton, Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def shown_connector_name(graph, node):
        name = node.getScriptName()
        try:
            items = list(graph.items())
        except RuntimeError:
            return ""
        for item in items:
            try:
                if str(item.data(0)) == "verticalConnectorName" and str(item.data(1)) == name and item.isVisible():
                    return str(hold(item).text())
            except RuntimeError:
                continue
        return ""

    def check_connected(graph, edges, case):
        """edges: [(node, input label)], each connected."""
        for node, port in edges:
            i = input_index(node, port)
            lab = label_of(graph, node, i)
            what = "%s: %s.%s" % (case, node.getScriptName(), port)
            if not check(lab is not None and lab["visible"], "%s's label is shown" % what):
                continue
            check(bool(lab["plate"]), "%s has a plate" % what)
            middle = pipe_middle(graph, node, i)
            if middle is None:
                middle = ((lab["p1"][0] + lab["p2"][0]) / 2.0, (lab["p1"][1] + lab["p2"][1]) / 2.0)
            text = rect_of(lab["corners"])
            centre = ((text[0] + text[2]) / 2.0, (text[1] + text[3]) / 2.0)
            check(abs(centre[0] - middle[0]) <= CENTRE_TOLERANCE and abs(centre[1] - middle[1]) <= CENTRE_TOLERANCE,
                  "%s is centred on its pipe's middle (%r, middle %r)" % (what, centre, middle))
            drawn = text_pixels(graph, lab)
            check(drawn > 0, "%s is drawn (%d text pixels)" % (what, drawn))

    def steps():
        gt.section("m653-preferences")
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        p = settings.getParam(NAMES_PREF)
        require(p is not None, "Preferences have a parameter named " + NAMES_PREF)
        check(p.getLabel() == NAMES_LABEL, "%s is labelled %r (got %r)" % (NAMES_PREF, NAMES_LABEL, p.getLabel()))
        check(p.getDefaultValue() == NAMES_HOVER, "%s defaults to hover (got %r)" % (NAMES_PREF, p.getDefaultValue()))
        options = [str(o) for o in p.getOptions()]
        check(options == NAMES_OPTIONS, "the choices are %r (got %r)" % (NAMES_OPTIONS, options))
        for name in REMOVED_PREFS:
            check(settings.getParam(name) is None, "Preferences have no parameter named " + name)
        set_pref(NAMES_PREF, NAMES_HOVER)
        set_pref(STYLE_PREF, STYLE_CLASSIC)

        loose = create("Merge", 0, 300)
        half = create("Merge", 400, 300)
        half_a = create("Constant", 130, 560)
        half.connectInput(input_index(half, "A"), half_a)
        blur = create("Blur", 800, 300)
        dangling = [(loose, ["A", "A2", "B", "Mask"]), (half, ["B", "A2", "Mask"]), (blur, ["Source", "Mask"])]
        dangling_nodes = [loose, half, half_a, blur]

        merge = create("Merge", 0, 1200)
        b_src = create("Constant", 0, 900)
        a_src = create("Constant", -360, 1000)
        m_src = create("Constant", 380, 1200)
        merge.connectInput(input_index(merge, "B"), b_src)
        merge.connectInput(input_index(merge, "A"), a_src)
        merge.connectInput(input_index(merge, "Mask"), m_src)
        under = create("Blur", 0, 1450)
        under.connectInput(input_index(under, "Source"), merge)
        short_src = create("Constant", 400, 1450)
        _, sh = short_src.getSize()[0:2]
        short_dst = create("Blur", 400, 1450 + sh + SHORT_GAP)
        short_dst.connectInput(input_index(short_dst, "Source"), short_src)
        connected = [(merge, "A"), (merge, "B"), (merge, "Mask"), (under, "Source")]
        connected_nodes = [merge, b_src, a_src, m_src, under, short_src, short_dst]

        app.clearSelection()
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        require(root_graph() is not None, "a visible node graph")

        for style, value in (("classic", STYLE_CLASSIC), ("vertical", STYLE_VERTICAL)):
            gt.section("m653-dangling-" + style)
            set_pref(STYLE_PREF, value)
            ok = yield ("until", lambda: style_of(root_graph(), loose) == style, POLL_TIMEOUT_S)
            require(ok, "the nodes are drawn in the %s style" % style)
            for selected in (False, True):
                case = "%s, %s" % (style, "selected" if selected else "unselected")
                show(root_graph(), dangling_nodes, 1.0)
                select([n for n, _ in dangling], selected)
                yield ("sleep", SETTLE_MS)
                graph = root_graph()
                if style == "classic":
                    for node, expected in dangling:
                        check_dangling(graph, node, expected, case)
                if style == "vertical":
                    at = hook(graph, "connectorAnchor", loose, input_index(loose, "B"))
                    require(bool(at), "the loose Merge has a B connector")
                    hover(graph, QPointF(at[0], at[1]))
                    yield ("sleep", SETTLE_MS)
                    got = shown_connector_name(root_graph(), loose)
                    check(got == "B", "%s: hovering the B connector names it beside the connector (got %r)" % (case, got))
                shoot(root_graph(), "m653-dangling-%s-%s.png" % (style, "selected" if selected else "unselected"))
                hover(root_graph(), QPointF(-2000.0, -2000.0))
        app.clearSelection()

        gt.section("m653-vertical-names")
        set_pref(STYLE_PREF, STYLE_VERTICAL)
        ok = yield ("until", lambda: style_of(root_graph(), loose) == "vertical", POLL_TIMEOUT_S)
        require(ok, "the nodes are drawn in the vertical style")
        show(root_graph(), dangling_nodes, 1.0)
        select([n for n, _ in dangling], False)
        set_pref(NAMES_PREF, NAMES_ALWAYS)
        yield ("sleep", SETTLE_MS)
        graph = root_graph()
        always_boxes = []
        for node, expected in dangling:
            rects = decoration_rects(graph, node)
            body = body_of(node)
            unconnected = [i for i in range(node.getMaxInputCount())
                           if node.getInput(i) is None and ("input:%d" % i) in rects]
            names = {i: rects.get("label:%d" % i) for i in unconnected}
            shown = {i: r for i, r in names.items() if r is not None and r[0]}
            what = "always: %s" % node.getScriptName()
            check(len(unconnected) > 0 and sorted(shown) == sorted(unconnected),
                  "%s names every unconnected input it draws (%r, shown %r)" % (what, unconnected, sorted(shown)))
            node_text = rects.get("name")
            for i, r in shown.items():
                box = r[1:]
                check(not overlap(box, body), "%s: the name of input %d is clear of the body (%r, body %r)" % (what, i, box, body))
                if node_text is not None and node_text[0]:
                    check(not overlap(box, node_text[1:]),
                          "%s: the name of input %d is clear of the node's own name text (%r, text %r)" % (what, i, box, node_text[1:]))
                drawn = ink_pixels(graph, box)
                check(drawn > 0, "%s: the name of input %d is drawn (%d text pixels)" % (what, i, drawn))
                if all(node.getInput(k) is None for k in range(node.getMaxInputCount())):
                    always_boxes.append(box)
                for j, other in shown.items():
                    if j > i:
                        check(not overlap(box, other[1:]), "%s: the names of inputs %d and %d do not overlap" % (what, i, j))
        shoot(graph, "m653-vertical-names-always.png")
        at = hook(graph, "connectorAnchor", loose, input_index(loose, "B"))
        require(bool(at), "the loose Merge has a B connector")
        hover(graph, QPointF(at[0], at[1]))
        yield ("sleep", SETTLE_MS)
        graph = root_graph()
        hovered = shown_connector_name(graph, loose)
        kept = decoration_rects(graph, loose).get("label:%d" % input_index(loose, "B"))
        check(hovered == "" and kept is not None and kept[0],
              "always: hovering the loose Merge's B connector keeps its name and adds no second one (hover name %r)" % hovered)
        hover(graph, QPointF(-2000.0, -2000.0))
        set_pref(NAMES_PREF, NAMES_HOVER)
        yield ("sleep", SETTLE_MS)
        graph = root_graph()
        for node, expected in dangling:
            hidden = [n for n, r in decoration_rects(graph, node).items() if n.startswith("label:") and r[0]]
            check(not hidden, "hover: %s shows no unconnected input names when not hovered (got %r)" % (node.getScriptName(), hidden))
        for box in always_boxes:
            drawn = ink_pixels(graph, box)
            check(drawn == 0, "hover: nothing is drawn where an always name was (%d text pixels)" % drawn)

        for style, value in (("classic", STYLE_CLASSIC), ("vertical", STYLE_VERTICAL)):
            gt.section("m653-connected-" + style)
            set_pref(STYLE_PREF, value)
            ok = yield ("until", lambda: style_of(root_graph(), merge) == style, POLL_TIMEOUT_S)
            require(ok, "the nodes are drawn in the %s style" % style)
            show(root_graph(), connected_nodes, 1.0)
            yield ("sleep", SETTLE_MS)
            check_connected(root_graph(), connected, style)
            short = label_of(root_graph(), short_dst, input_index(short_dst, "Source"))
            check(short is not None and not short["visible"], "%s: the label of a pipe shorter than it is hidden" % style)
            shoot(root_graph(), "m653-connected-%s.png" % style)
            show(root_graph(), connected_nodes, 0.5)
            yield ("sleep", SETTLE_MS)
            check_connected(root_graph(), connected, style + ", zoom 0.5")

        gt.section("m653-low-detail")
        set_pref(STYLE_PREF, STYLE_CLASSIC)
        ok = yield ("until", lambda: style_of(root_graph(), merge) == "classic", POLL_TIMEOUT_S)
        require(ok, "the nodes are back in the classic style")
        show(root_graph(), connected_nodes, LOW_DETAIL_ZOOM)
        yield ("sleep", SETTLE_MS)
        b = label_of(root_graph(), merge, input_index(merge, "B"))
        far = text_pixels(root_graph(), b) if b is not None else 0
        check(far == 0, "at the low level of detail the B label is not drawn (%d text pixels)" % far)

        gt.section("m653-hide-inputs")
        hidden = create("Merge", HIDDEN_AT[0], HIDDEN_AT[1])
        app.clearSelection()
        hidden.getParam("hideInputs").setValue(True)
        hidden.setPosition(HIDDEN_MOVED_TO[0], HIDDEN_MOVED_TO[1])
        show(root_graph(), [hidden], 1.0)
        yield ("sleep", SETTLE_MS)
        shown = [lab["text"] for lab in dangling_labels(root_graph(), hidden)]
        check(not shown, "hide inputs, unselected: %s shows no input labels (got %r)" % (hidden.getScriptName(), shown))
        select([hidden], True)
        yield ("sleep", SETTLE_MS)
        check_dangling(root_graph(), hidden, ["A", "A2", "B", "Mask"], "hide inputs, selected")
        shoot(root_graph(), "m653-hide-inputs-selected.png")
        app.clearSelection()

        gt.section("m653-ports")
        sg.park_viewer(app)
        builder = create(sg.BUILDER, 0, 2000)
        graph = yield from pg.show_builder(app, builder)
        texture = create(TEXTURE, -400, 0, builder)
        bsdf = create(BSDF, 0, 0, builder)
        maths = create(MATH, 0, 600, builder)
        maths.getParam("portFold").setValue(pg.FOLDS.index("all"))
        sg.connect(texture, "color", bsdf, "base_color")
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(builder)
        require(graph is not None, "the builder's graph is shown")
        check(style_of(graph, maths) == "ports", "the shader nodes are drawn in the ports style (got %r)" % style_of(graph, maths))
        for selected in (False, True):
            case = "ports, %s" % ("selected" if selected else "unselected")
            show(sg.graph_of(builder), [maths], 1.0)
            select([maths], selected)
            yield ("sleep", SETTLE_MS)
            graph = sg.graph_of(builder)
            ports = pg.items(graph, "input", pg.full_name(builder, maths))
            rows = sorted(((item.scenePos().y(), str(item.data(1))) for item in ports))
            check(len(rows) > 1, "%s: %s lists its inputs on its body (got %r)" % (case, maths.getScriptName(), [r[1] for r in rows]))
            for (y, name), (next_y, other) in zip(rows, rows[1:]):
                check(next_y - y >= PORT_ROW_MIN_PITCH, "%s: the rows of %s and %s do not overlap (pitch %.1f)" % (case, name, other, next_y - y))
            shoot(sg.graph_of(builder), "m653-dangling-ports-%s.png" % ("selected" if selected else "unselected"))
        app.clearSelection()
        show(sg.graph_of(builder), [texture, bsdf], 1.0)
        yield ("sleep", SETTLE_MS)
        check_connected(sg.graph_of(builder), [(bsdf, "base_color")], "ports")
        shoot(sg.graph_of(builder), "m653-connected-ports.png")

        restore_prefs()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
