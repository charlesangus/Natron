"""Geometry nodes are drawn in the vertical style.

Checks that GeoTransform and GeoMerge get the vertical item, that GeoMerge's body widens as
inputs are connected, that hovering a connector, or just outside its dot, names it, and that no shown badge (the error and
warning badge included) or icon covers a connector dot, the name or another badge. Shown badges
make one row that starts on the body's left edge and closes up when one is hidden, and Merge's
operator icon lies inside the body beside the plug-in icon; the classic style keeps fixed badge
places. Also checks that ports keep off the body's corners, are named beside them on hover (a mask
and a spare input too), are filled with the colour of the pipe they take, and that a two-line label
is drawn whole. Last, a vertical Viewer shows only its connected inputs and one spare after them,
widening as inputs are connected one by one and shrinking back as they are disconnected. Shots each
node plain, GeoMerge with an attribute-conflict warning, GeoWrangle with a compile error, a node with
a label, nodes of the three families together, Merge with one badge and with two, and the Viewer with
its inputs connected, one file each.
"""

import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 600
SHOT_ZOOM = 2.0
# The three families side by side just fit the width of the default layout's node graph.
FAMILY_ZOOM = 1.5
MERGE_INPUTS = 10
# Enough connected inputs for the shown connectors to need more than the default width.
VIEWER_INPUTS = 5
DEFAULT_BODY_WIDTH = 80.0
DEFAULT_BODY_HEIGHT = 38.0
# The corner radius plus the port radius.
PORT_INSET = 13.0
# Diagonally off a port's centre: outside the drawn dot (7, 8.4 hovered), inside its hit area (12).
OFF_PORT = 7.0
STYLES = ("classic", "vertical")
STYLE_VERTICAL = 1
STYLE_PREFS = ("imageNodeStyle", "usdNodeStyle", "geometryNodeStyle")
SCENE_COLOUR = (0.9, 0.2, 0.1)
COLOUR_TOLERANCE = 12
INK_CONTRAST = 60
# How far apart, in scene units, the badges of a row may be, and the slack for whole-pixel places.
BADGE_GAP = 4.0
BADGE_SLACK = 1.5
# From the body outwards.
BADGE_ORDER = ("message", "template", "linkedNode", "expression", "passThrough", "availableViews", "streamIssues",
               "mergeConflict", "changeMarker", "forcedFallback")
LABEL = "first line\nsecond line"

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, QRectF, QSizeF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication

    import graph_frame_util as gf
    import guitest as gt
    from guitest import check, node_error, plugin_problem, require, run, section, viewer_up, widgets_of

    settings = NatronEngine.natron.getSettings()
    _held = []
    _saved_prefs = {}

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def tagged(role, node):
        """The graph items whose data(0) is role and data(1) is node's name."""
        view = graph_view()
        if view is None:
            return []
        name = node.getScriptName()
        found = []
        try:
            items = list(view.items())
        except RuntimeError:
            return []
        for item in items:
            try:
                if str(item.data(0)) == role and str(item.data(1)) == name:
                    found.append(hold(item))
            except RuntimeError:
                continue
        return found

    def decoration_rects(node):
        """[(name, shown, (x, y, w, h))] of node's badges, icons and connector dots, in scene coordinates."""
        got = QMetaObject.invokeMethod(graph_view(), "nodeDecorationRects", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return [(str(r[0]), bool(r[1]), tuple(float(v) for v in r[2:6])) for r in (got or [])]

    def overlap(a, b):
        eps = 0.01
        return (a[0] + eps < b[0] + b[2] and b[0] + eps < a[0] + a[2]
                and a[1] + eps < b[1] + b[3] and b[1] + eps < a[1] + a[3])

    def check_decorations_clear(node, case):
        """Every shown badge and icon stays off the connectors, the name and each other, and the badges are in a row."""
        rects = decoration_rects(node)
        decorations = [(n, r) for n, shown, r in rects if n.startswith(("badge:", "icon:")) and shown]
        covered = [(n, r) for n, shown, r in rects if not n.startswith(("badge:", "icon:")) and shown]
        check(any(n == "badge:message" for n, _, _ in rects) and any(n == "output" for n, _ in covered),
              "%s: the decoration hook reports the message badge and the output dot (got %r)" % (case, rects))
        hits = [(d, c) for d, dr in decorations for c, cr in covered if overlap(dr, cr)]
        check(not hits, "%s: no badge or icon covers a connector or the name (got %r)" % (case, hits))
        clashes = [(a, b) for i, (a, ar) in enumerate(decorations) for b, br in decorations[i + 1:] if overlap(ar, br)]
        check(not clashes, "%s: no two badges or icons overlap (got %r)" % (case, clashes))
        check_badge_row(node, case)
        return rects

    def shown_badges(node):
        """The kinds of node's shown badges, from the body outwards."""
        shown = set(n.split(":")[1] for n, on, _ in decoration_rects(node) if on and n.startswith("badge:"))
        return [kind for kind in BADGE_ORDER if kind in shown]

    def check_badge_row(node, case):
        """The nearest shown badge straddles the body's left edge and the others follow it closely."""
        rects = dict((n, r) for n, _, r in decoration_rects(node))
        x, y, _w, h = node_box(node)
        inner = None
        for kind in shown_badges(node):
            bx, by, bw, bh = rects["badge:" + kind]
            check(abs(by + bh / 2.0 - y - h / 2.0) <= BADGE_SLACK,
                  "%s: the %s badge is level with the body's middle (%.1f in %.1f)" % (case, kind, by + bh / 2.0 - y, h))
            if inner is None:
                check(abs(bx + bw / 2.0 - x) <= BADGE_SLACK,
                      "%s: the %s badge straddles the body's left edge (centre %.1f from it)" % (case, kind, bx + bw / 2.0 - x))
            else:
                gap = inner - bx - bw
                check(-0.01 <= gap <= BADGE_GAP, "%s: the %s badge is next to the one before it (gap %.1f)" % (case, kind, gap))
            inner = bx

    def check_preset_icon(node, case):
        """The operator icon is inside the body, left of the plug-in icon, itself in the body's middle."""
        rects = dict((n, r) for n, shown, r in decoration_rects(node) if shown)
        if not check("icon:preset" in rects and "icon:plugin" in rects, "%s: both icons are shown (got %r)" % (case, sorted(rects))):
            return
        x, y, w, h = node_box(node)
        px, py, pw, ph = rects["icon:preset"]
        ix, iy, iw, ih = rects["icon:plugin"]
        check(px >= x and py >= y and px + pw <= x + w and py + ph <= y + h,
              "%s: the operator icon is inside the body (%r in %r)" % (case, rects["icon:preset"], (x, y, w, h)))
        check(pw >= 10.0, "%s: the operator icon is large enough to read (%.1f wide)" % (case, pw))
        check(px + pw <= ix + 0.01, "%s: the operator icon is left of the plug-in icon (%.1f, %.1f)" % (case, px + pw, ix))
        check(abs(py + ph / 2.0 - y - h / 2.0) <= 1.0, "%s: the operator icon is centred vertically" % case)
        check(abs(ix + iw / 2.0 - x - w / 2.0) <= 1.0 and abs(iy + ih / 2.0 - y - h / 2.0) <= 1.0,
              "%s: the plug-in icon is in the middle of the body" % case)

    def style_of(node):
        got = QMetaObject.invokeMethod(graph_view(), "nodeItemState", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                       Q_ARG(str, node.getScriptName()))
        return str(got[0]) if got else None

    def badge_centres(node):
        """{kind: (x, y)} of every badge, shown or not, relative to the body's top left corner."""
        x, y, _w, _h = node_box(node)
        return dict((n.split(":")[1], (r[0] + r[2] / 2.0 - x, r[1] + r[3] / 2.0 - y))
                    for n, _, r in decoration_rects(node) if n.startswith("badge:"))

    def near(a, b):
        return abs(a[0] - b[0]) <= BADGE_SLACK and abs(a[1] - b[1]) <= BADGE_SLACK

    def set_pref(name, *values):
        p = settings.getParam(name)
        require(p is not None, "Preferences have a parameter named " + name)
        if name not in _saved_prefs:
            _saved_prefs[name] = [p.getValue(d) for d in range(len(values))] if len(values) > 1 else [p.getValue()]
        write_pref(p, values)

    def write_pref(p, values):
        if len(values) > 1:
            for d, value in enumerate(values):
                p.setValue(value, d)
        else:
            p.setValue(values[0])
        settings.saveSettings()
        QApplication.processEvents()

    def restore_prefs():
        for name, values in _saved_prefs.items():
            write_pref(settings.getParam(name), values)

    def hook(method, node, input_nb):
        return QMetaObject.invokeMethod(graph_view(), method, Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                        Q_ARG(str, node.getScriptName()), Q_ARG(int, input_nb))

    def anchor(node, input_nb):
        """Scene point of node's port for input_nb, -1 for its output."""
        got = hook("connectorAnchor", node, input_nb)
        require(bool(got), "%s has a port %d" % (node.getScriptName(), input_nb))
        return QPointF(got[0], got[1])

    def drawn_inputs(node):
        return sorted(int(n.split(":")[1]) for n, _, _ in decoration_rects(node) if n.startswith("input:"))

    def mask_input(node):
        """The first drawn input whose port is on the right side, None without one."""
        for i in drawn_inputs(node):
            if hook("connectorAnchor", node, i)[2] > 0.5:
                return i
        return None

    def check_inset(node, case):
        x, y, w, h = node_box(node)
        for i in drawn_inputs(node) + [-1]:
            p = anchor(node, i)
            along, length = (p.y() - y, h) if i >= 0 and hook("connectorAnchor", node, i)[2] > 0.5 else (p.x() - x, w)
            check(PORT_INSET - 0.5 <= along <= length - PORT_INSET + 0.5,
                  "%s: port %d keeps off the rounded corners (%.1f along a side of %.1f)" % (case, i, along, length))

    def check_no_dangling(node, case):
        for i in drawn_inputs(node) + [-1]:
            got = hook("edgeGeometry", node, i)
            if got and (i < 0 or node.getInput(i) is None):
                check(not bool(got[1]), "%s: no dangling pipe is drawn for port %d" % (case, i))

    def check_name_beside(node, input_nb, expected, case):
        """Hovering the port names it on text beside the port, clear of the body and the node's name."""
        at = anchor(node, input_nb)
        hover(at)
        got = shown_connector_name(node)
        check(got == expected, "%s: hovering the port names it %s (got %r)" % (case, expected, got))
        rects = dict((n, r) for n, shown, r in decoration_rects(node) if shown)
        text = rects.get("hover:name")
        if not check(text is not None, "%s: the port's name is drawn" % case):
            return
        check(not overlap(text, node_box(node)), "%s: the port's name is clear of the body (%r)" % (case, text))
        check("name" not in rects or not overlap(text, rects["name"]), "%s: the port's name is clear of the node's (%r)" % (case, text))
        dx = max(text[0] - at.x(), 0.0, at.x() - text[0] - text[2])
        dy = max(text[1] - at.y(), 0.0, at.y() - text[1] - text[3])
        check(dx <= 20.0 and dy <= 30.0, "%s: the port's name is next to it (%.1f, %.1f away)" % (case, dx, dy))
        check_no_dangling(node, case + ", hovered")

    def rgb(name):
        return tuple(int(name[i:i + 2], 16) for i in (1, 3, 5))

    def check_port_colours(node, case):
        """Each port is filled, on screen, with the colour its pipe is drawn in."""
        QApplication.processEvents()
        view = graph_view()
        image = view.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        for i in drawn_inputs(node) + [-1]:
            colours = [str(c) for c in (hook("connectorColors", node, i) or [])]
            if not check(len(colours) == 2, "%s: port %d has a colour" % (case, i)):
                continue
            check(colours[0] == colours[1], "%s: port %d has its pipe's colour (port %s, pipe %s)" % (case, i, colours[0], colours[1]))
            at = anchor(node, i)
            if not check(gf.open_area_of(view, QRectF(at, QSizeF(1.0, 1.0))) is not None, "%s: port %d is in view" % (case, i)):
                continue
            p = view.mapFromScene(at)
            seen = image.pixelColor(int(p.x() * ratio), int(p.y() * ratio))
            off = max(abs(a - b) for a, b in zip(rgb(colours[0]), (seen.red(), seen.green(), seen.blue())))
            check(off <= COLOUR_TOLERANCE, "%s: port %d is drawn in %s (got %s)" % (case, i, colours[0], seen.name()))

    def bands_with_ink(rect, count):
        """Whether each of count equal bands of the scene rect shows text on its background."""
        QApplication.processEvents()
        view = graph_view()
        image = view.viewport().grab().toImage()
        ratio = image.devicePixelRatio()
        tl = view.mapFromScene(QPointF(rect[0], rect[1])) * ratio
        br = view.mapFromScene(QPointF(rect[0] + rect[2], rect[1] + rect[3])) * ratio
        if tl.x() < 0 or tl.y() < 0 or br.x() >= image.width() or br.y() >= image.height():
            return []
        found = []
        for band in range(count):
            y0 = tl.y() + (br.y() - tl.y()) * band // count
            y1 = tl.y() + (br.y() - tl.y()) * (band + 1) // count
            levels = [image.pixelColor(px, py).lightness() for py in range(int(y0), int(y1)) for px in range(int(tl.x()), int(br.x()))]
            found.append(bool(levels) and max(levels) - min(levels) >= INK_CONTRAST)
        return found

    def node_box(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def view_on(node, zoom):
        gf.frame(graph_view(), [node], zoom)

    def hover(scene_pos):
        view = graph_view()
        pos = view.mapFromScene(scene_pos)
        QApplication.sendEvent(view.viewport(), QMouseEvent(QEvent.MouseMove, QPointF(pos), view.viewport().mapToGlobal(QPointF(pos)), Qt.NoButton, Qt.NoButton, Qt.NoModifier))
        QApplication.processEvents()

    def shown_connector_name(node):
        for item in tagged("verticalConnectorName", node):
            if item.isVisible():
                return str(item.text())
        return ""

    def save_crop(node, name):
        gf.save_nodes(graph_view(), [node], name)

    def show_on_viewer(viewer, node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "the Viewer shows " + node.getScriptName())

    def steps():
        try:
            yield from checks()
        finally:
            restore_prefs()

    def checks():
        ok = yield ("until", lambda: bool(widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")

        section("setup")
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 600)
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is visible")
        transform = make("GeoTransform", 0, 0)
        merge = make("GeoMerge", 400, 0)
        read = make("Read", 800, 0)
        app.clearSelection()
        yield ("sleep", SETTLE_MS)

        section("item type")
        check(len(tagged("verticalNode", transform)) == 1, "GeoTransform is drawn in the vertical style")
        check(len(tagged("verticalNode", merge)) == 1, "GeoMerge is drawn in the vertical style")
        check(len(tagged("verticalNode", read)) == 0, "a Read keeps the classic style")
        check(len(tagged("verticalConnectorName", transform)) == 1, "GeoTransform has a connector name item")
        check_decorations_clear(transform, "GeoTransform")
        check(abs(node_box(transform)[3] - DEFAULT_BODY_HEIGHT) < 1.0, "a vertical body is %g high (got %g)"
              % (DEFAULT_BODY_HEIGHT, node_box(transform)[3]))
        for node in (transform, merge):
            check_no_dangling(node, node.getScriptName())
            check_inset(node, node.getScriptName())

        section("plain shots")
        view_on(transform, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(transform, "vertical_geotransform.png")
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_geomerge.png")

        section("hover")
        view_on(transform, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        x, y, w, h = node_box(transform)
        check_name_beside(transform, 0, "Source", "GeoTransform's input")
        yield ("sleep", SETTLE_MS)
        check_name_beside(transform, -1, "Output", "GeoTransform's output")
        yield ("sleep", SETTLE_MS)
        save_crop(transform, "vertical_geotransform_hover.png")
        hover(QPointF(x - 4.0 * w, y - 4.0 * h))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(transform)
        check(got == "", "moving away hides the connector name (got %r)" % got)
        at = anchor(transform, 0)
        hover(QPointF(at.x() + OFF_PORT, at.y() - OFF_PORT))
        yield ("sleep", SETTLE_MS)
        got = shown_connector_name(transform)
        check(got == "Source", "hovering just outside the drawn input dot names it (got %r)" % got)
        hover(QPointF(x - 4.0 * w, y - 4.0 * h))
        yield ("sleep", SETTLE_MS)

        section("width")
        start_width = node_box(merge)[2]
        check(abs(start_width - DEFAULT_BODY_WIDTH) < 1.0, "an unconnected GeoMerge keeps the default width (%g)" % start_width)
        sources = []
        for i in range(MERGE_INPUTS):
            source = make("GeoPrimitive", 300 + 60 * i, -250)
            require(merge.connectInput(i, source), "connect GeoMerge input %d" % i)
            sources.append(source)
        yield ("sleep", SETTLE_MS)
        wide_width = node_box(merge)[2]
        check(wide_width > start_width + 1.0, "GeoMerge widens with %d inputs (%g -> %g)" % (MERGE_INPUTS, start_width, wide_width))
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        x, y, w, h = node_box(merge)
        check_inset(merge, "GeoMerge with %d inputs" % MERGE_INPUTS)
        spare = max(drawn_inputs(merge))
        check(merge.getInput(spare) is None, "GeoMerge offers a spare input after its connected ones (%d)" % spare)
        check_name_beside(merge, spare, merge.getInputLabel(spare), "GeoMerge's spare input")
        check_name_beside(merge, 0, "0", "GeoMerge's first input")
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_geomerge_wide.png")
        check_decorations_clear(merge, "GeoMerge with %d inputs" % MERGE_INPUTS)
        for i in range(MERGE_INPUTS):
            merge.disconnectInput(i)
        hover(QPointF(x - 4.0 * w, y - 4.0 * h))
        yield ("sleep", SETTLE_MS)

        section("warning")
        tag_a = make("GeoWrangle", 300, -120)
        tag_b = make("GeoWrangle", 360, -120)
        require(tag_a.connectInput(0, sources[0]), "connect the first tagging GeoWrangle")
        require(tag_b.connectInput(0, sources[1]), "connect the second tagging GeoWrangle")
        tag_a.getParam("snippet").setValue('s@tag = "a";')
        tag_b.getParam("snippet").setValue("f@tag = 1;")
        require(merge.connectInput(0, tag_a), "merge the string tag")
        require(merge.connectInput(1, tag_b), "merge the float tag")
        show_on_viewer(viewer, merge)
        ok = yield ("until", lambda: bool(node_error(merge)), POLL_TIMEOUT_S)
        check(ok, "GeoMerge warns about the conflicting tag attribute (got %r)" % node_error(merge))
        yield ("sleep", SETTLE_MS)
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_geomerge_warning.png")
        rects = check_decorations_clear(merge, "GeoMerge warning")
        check(any(n == "badge:message" and shown for n, shown, _ in rects), "GeoMerge shows its warning badge (got %r)" % rects)
        template = merge.getParam("templateDisplay")
        if check(template is not None, "GeoMerge has the Template Display parameter"):
            template.setValue(True)
            ok = yield ("until", lambda: shown_badges(merge)[0:2] == ["message", "template"], POLL_TIMEOUT_S)
            check(ok, "GeoMerge shows its warning and template badges, the warning nearest (got %r)" % shown_badges(merge))
            check_decorations_clear(merge, "GeoMerge warning and template")
            template.setValue(False)

        section("error")
        wrangle = make("GeoWrangle", 800, 300)
        require(wrangle.connectInput(0, sources[2]), "connect the broken GeoWrangle")
        wrangle.getParam("snippet").setValue("this is not a snippet")
        show_on_viewer(viewer, wrangle)
        ok = yield ("until", lambda: bool(node_error(wrangle)), POLL_TIMEOUT_S)
        check(ok, "GeoWrangle reports its compile error (got %r)" % node_error(wrangle))
        yield ("sleep", SETTLE_MS)
        view_on(wrangle, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(wrangle, "vertical_geowrangle_error.png")
        rects = check_decorations_clear(wrangle, "GeoWrangle error")
        check(any(n == "badge:message" and shown for n, shown, _ in rects), "GeoWrangle shows its error badge (got %r)" % rects)

        section("custom label")
        labelled = make("GeoTransform", 1600, 0)
        labelled.getParam("label").setValue(LABEL.split("\n")[0])
        yield ("sleep", SETTLE_MS)
        one_line = dict((n, r) for n, shown, r in decoration_rects(labelled) if shown)["name"]
        labelled.getParam("label").setValue(LABEL)
        app.clearSelection()
        view_on(labelled, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        two_lines = dict((n, r) for n, shown, r in decoration_rects(labelled) if shown)["name"]
        check(two_lines[3] >= 1.25 * one_line[3], "the second line of a label makes the text taller (%.1f -> %.1f)" % (one_line[3], two_lines[3]))
        check(not overlap(two_lines, node_box(labelled)), "the label is clear of the body (%r)" % (two_lines,))
        ink = bands_with_ink(two_lines, 3)
        check(ink == [True] * 3, "the name and both lines of the label are drawn (got %r)" % ink)
        check_decorations_clear(labelled, "GeoTransform with a label")
        save_crop(labelled, "vertical_custom_label.png")

        section("port colours")
        for pref in STYLE_PREFS:
            set_pref(pref, STYLE_VERTICAL)
        constant = make("Constant", 2400, -120)
        image_merge = make("Merge", 2400, 0)
        camera = make("USDCamera", 2650, -120)
        usd_merge = make("USDMerge", 2650, 0)
        primitive = make("GeoPrimitive", 2900, -120)
        displace = make("GeoDisplace", 2900, 0)
        require(image_merge.connectInput(0, constant), "connect Constant to Merge")
        require(usd_merge.connectInput(0, camera), "connect USDCamera to USDMerge")
        require(displace.connectInput(0, primitive), "connect GeoPrimitive to GeoDisplace")
        family = (constant, image_merge, camera, usd_merge, primitive, displace)
        ok = yield ("until", lambda: all(len(tagged("verticalNode", n)) == 1 for n in family), POLL_TIMEOUT_S)
        require(ok, "image, USD and geometry nodes are all drawn in the vertical style")
        app.clearSelection()
        view = graph_view()
        gf.enlarge_graph_pane(view)
        yield ("sleep", SETTLE_MS)
        gf.frame(view, family, FAMILY_ZOOM)
        hover(QPointF(2600.0, -50.0))
        yield ("sleep", SETTLE_MS)
        for node in family:
            check_port_colours(node, node.getScriptName())
            check_no_dangling(node, node.getScriptName())
            check_inset(node, node.getScriptName())
            check_decorations_clear(node, node.getScriptName())
        fills = [str(hook("connectorColors", n, -1)[0]) for n in (constant, camera, primitive)]
        check(len(set(fills)) == 3, "image, USD and geometry outputs have their own colours (got %r)" % fills)
        gf.save_nodes(view, family, "vertical_ports_colours.png")

        mask = mask_input(image_merge)
        if check(mask is not None, "Merge's mask port is on the right side"):
            view_on(image_merge, SHOT_ZOOM)
            yield ("sleep", SETTLE_MS)
            check_name_beside(image_merge, mask, image_merge.getInputLabel(mask), "Merge's mask")
            hover(QPointF(2400.0, 200.0))

        set_pref("sceneEdges", *SCENE_COLOUR)
        view_on(usd_merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        check(str(hook("connectorColors", usd_merge, -1)[0]) != fills[1], "a new Scene Edges colour reaches the ports")
        check_port_colours(usd_merge, "USDMerge with a new Scene Edges colour")

        yield from badge_checks(image_merge, viewer)

    def badge_checks(merge, viewer):
        section("badges and the operator icon")
        ok = yield ("until", lambda: shown_badges(merge) == ["passThrough"], POLL_TIMEOUT_S)
        check(ok, "Merge with only B connected shows its pass-through badge alone (got %r)" % shown_badges(merge))
        alone = badge_centres(merge)["passThrough"]
        check_preset_icon(merge, "Merge")
        check_decorations_clear(merge, "Merge passing through")
        view_on(merge, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_merge_badge.png")

        other = make("Merge", 2400, 300)
        mix = merge.getParam("mix")
        require(mix is not None, "Merge has a mix parameter")

        def express(on):
            text = "%s.mix.getValue(0)" % other.getScriptName() if on else ""
            require(mix.setExpression(text, False, 0), "%s the expression on Merge's mix" % ("set" if on else "clear"))
            expected = ["expression", "passThrough"] if on else ["passThrough"]
            return ("until", lambda: shown_badges(merge) == expected, POLL_TIMEOUT_S)

        ok = yield express(True)
        check(ok, "Merge shows two badges (got %r)" % shown_badges(merge))
        check(badge_centres(merge)["passThrough"][0] < alone[0] - 5.0, "the pass-through badge makes room for the expression one")
        check_decorations_clear(merge, "Merge with an expression")
        yield ("sleep", SETTLE_MS)
        save_crop(merge, "vertical_merge_two_badges.png")
        ok = yield express(False)
        check(ok and near(badge_centres(merge)["passThrough"], alone),
              "the pass-through badge moves back to the body once the expression is gone (%r, was %r)"
              % (badge_centres(merge)["passThrough"], alone))
        check_decorations_clear(merge, "Merge without the expression")

        set_pref("imageNodeStyle", STYLES.index("classic"))
        ok = yield ("until", lambda: style_of(merge) == "classic" and "passThrough" in shown_badges(merge), POLL_TIMEOUT_S)
        require(ok, "Merge is drawn in the classic style with its pass-through badge")
        yield ("sleep", SETTLE_MS)
        before = badge_centres(merge)
        ok = yield express(True)
        check(ok, "classic: the expression badge is shown")
        during = badge_centres(merge)
        check(all(near(before[k], during[k]) for k in before),
              "classic: showing a badge moves no other (%r -> %r)" % (before, during))
        _x, _y, w, h = node_box(merge)
        places = {"expression": (w, 0.0), "passThrough": (w, h), "availableViews": (0.0, 0.0), "linkedNode": (0.0, h)}
        check(all(near(during[k], at) for k, at in places.items()),
              "classic: the badges sit on the body's corners (got %r, expected %r)" % (during, places))
        yield express(False)

        set_pref("imageNodeStyle", STYLE_VERTICAL)
        ok = yield ("until", lambda: style_of(merge) == "vertical" and shown_badges(merge) == ["passThrough"], POLL_TIMEOUT_S)
        require(ok, "Merge is back in the vertical style")
        yield ("sleep", SETTLE_MS)
        merge.createLinkedNode()
        ok = yield ("until", lambda: shown_badges(merge) == ["linkedNode", "passThrough"], POLL_TIMEOUT_S)
        check(ok, "a Linked Node adds its badge before the pass-through one (got %r)" % shown_badges(merge))
        check_preset_icon(merge, "Merge with a Linked Node")
        check_decorations_clear(merge, "Merge with a Linked Node")

        section("many inputs")
        for i in range(viewer.getMaxInputCount()):
            if viewer.getInput(i) is not None:
                viewer.disconnectInput(i)
        ok = yield ("until", lambda: style_of(viewer) == "vertical", POLL_TIMEOUT_S)
        require(ok, "the Viewer is drawn in the vertical style (got %r)" % style_of(viewer))
        yield ("sleep", SETTLE_MS)
        check(drawn_inputs(viewer) == [0], "an unconnected Viewer shows only its first input (got %r)" % drawn_inputs(viewer))
        widths = [node_box(viewer)[2]]
        check(abs(widths[0] - DEFAULT_BODY_WIDTH) < 1.0, "an unconnected Viewer keeps the default width (%g)" % widths[0])
        feeds = [make("Constant", -300 + 120 * i, 300) for i in range(VIEWER_INPUTS)]
        for i, feed in enumerate(feeds):
            require(viewer.connectInput(i, feed), "connect Viewer input %d" % i)
            ok = yield ("until", lambda: drawn_inputs(viewer) == list(range(i + 2)), POLL_TIMEOUT_S)
            check(ok, "with %d inputs connected the Viewer shows them and a spare (got %r)" % (i + 1, drawn_inputs(viewer)))
            widths.append(node_box(viewer)[2])
            check(widths[-1] >= widths[-2] - 0.5, "connecting input %d does not narrow the Viewer (%g -> %g)" % (i, widths[-2], widths[-1]))
        check(viewer.getInput(VIEWER_INPUTS) is None, "the spare after the connected inputs is free")
        check(widths[-1] > widths[0] + 1.0, "the Viewer widens with %d inputs (%g -> %g)" % (VIEWER_INPUTS, widths[0], widths[-1]))
        view_on(viewer, SHOT_ZOOM)
        yield ("sleep", SETTLE_MS)
        check_inset(viewer, "Viewer with %d inputs" % VIEWER_INPUTS)
        save_crop(viewer, "vertical_viewer_many_inputs.png")
        for i in reversed(range(VIEWER_INPUTS)):
            viewer.disconnectInput(i)
            ok = yield ("until", lambda: drawn_inputs(viewer) == list(range(i + 1)), POLL_TIMEOUT_S)
            check(ok, "with input %d disconnected the trailing free inputs hide (got %r)" % (i, drawn_inputs(viewer)))
        narrow = node_box(viewer)[2]
        check(abs(narrow - widths[0]) < 1.0, "the Viewer shrinks back once disconnected (%g, was %g)" % (narrow, widths[0]))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
