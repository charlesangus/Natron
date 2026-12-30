"""A GUI test of the node shapes: Anchor, Link and Local Link tiles carry no plug-in icon, and pipes
end on the outline of the body they meet, whether that body is a pill (Anchor, Link, Local Link), a
circle (Dot), a diamond (Switch) or a rect (classic). A Switch is laid out in each Shaped Node Icon
Placement: its icon centred in the diamond with the label to the right, its icon left of the
diamond below its middle with the label inside, and no icon. Zoomed out to the low level of detail
the Switch, selected or not, is still a diamond, and in the Nub output style the output nub of a
Switch with no output is a whole disc under the diamond's lower tip. One screenshot is saved per
tile kind.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m1077-shapes/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m1077_node_shapes.py <AppImage or build/fast/App/Natron>'

Shots: m1077-classic.png, m1077-dot.png, m1077-backdrop.png, m1077-vertical.png, m1077-ports.png,
m1077-anchor.png, m1077-link.png, m1077-locallink.png, m1077-switch-centred.png,
m1077-switch-beside.png, m1077-switch-low-detail.png, m1077-switch-output.png.
"""
import math
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import NatronEngine
from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QPointF, QRectF, Qt
from PySide6.QtGui import QFontMetrics
from PySide6.QtWidgets import QApplication

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

ANCHOR_NAME = "ShapeAnchor"
SHADER = "cycles_math"
BUILDER = "USDMaterialBuilder"
GEOMETRY_STYLE_PREF = "geometryNodeStyle"
STYLE_VERTICAL = 1
ICON_PLACEMENT_PREF = "shapedNodeIconPlacement"
ICON_PLACEMENTS = (("centred", 0), ("beside", 1), ("none", 2))
OUTPUT_STYLE_PREF = "outputStyle"
OUTPUT_STYLE_NUB = 1
OUTPUT_STUB_LENGTH_PREF = "outputStubLength"
# Edge.cpp's OUTPUT_NUB_RADIUS_PER_STUB_LENGTH.
NUB_RADIUS_PER_STUB_LENGTH = 0.6
# Below this many viewport pixels of text height the graph draws its low level of detail.
LOW_DETAIL_TEXT_HEIGHT_PX = 4.0
LOW_DETAIL_FACTOR = 0.9
# How far in from each corner of the Switch's rect, as a fraction of its size, the corner samples are.
CORNER_SAMPLE = 0.08
COLOUR_TOLERANCE = 40
# Pens and whole-pixel item placement keep a pipe's end a little off the ideal outline.
OUTLINE_SLACK = 2.5
SHOT_ZOOM = 2.0

settings = NatronEngine.natron.getSettings()
_saved_prefs = {}
_held = []


def hold(w):
    """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
    if w is not None and not any(x is w for x in _held):
        _held.append(w)
    return w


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
        settings.getParam(name).setValue(value)
    settings.saveSettings()
    QApplication.processEvents()


def hook(graph, method, node, *extra):
    args = [Q_ARG(str, node.getScriptName())] + list(extra)
    return QMetaObject.invokeMethod(graph, method, Qt.DirectConnection, Q_RETURN_ARG("QVariantList"), *args)


def item_style(graph, node):
    got = hook(graph, "nodeItemState", node)
    return str(got[0]) if got else None


def body_kind(graph, node):
    """The body kind nodeItemState reports for node (rect, rounded, pill, circle or path)."""
    got = hook(graph, "nodeItemState", node)
    return str(got[4]) if got and len(got) > 4 else None


def plugin_icon_shown(node):
    """Whether node's tile reports a shown plug-in icon among its decorations."""
    got = hook(fa.root_graph(), "nodeDecorationRects", node) or []
    return any(str(r[0]) == "icon:plugin" and bool(r[1]) for r in got)


def shape_layout(graph, node):
    """(icon area, body, icon shown, icon, label) of node's tile in scene rects, None without one."""
    got = hook(graph, "nodeShapeLayout", node)
    if not got or len(got) < 14:
        return None
    rect = lambda i: QRectF(float(got[i]), float(got[i + 1]), float(got[i + 2]), float(got[i + 3]))
    return str(got[0]), rect(1), bool(got[5]), rect(6), rect(10)


def near(a, b, slack=1.0):
    return abs(a - b) <= slack


def edge_ends(node, input_nb):
    """(is_pipe, visible, source end, node end) of node's input edge input_nb, None without one."""
    got = hook(fa.root_graph(), "edgeGeometry", node, Q_ARG(int, input_nb))
    if not got or len(got) < 10:
        return None
    points = [QPointF(float(got[i + 1]), float(got[i + 2])) for i in range(4, len(got) - 2, 3)]
    return bool(got[0]), bool(got[1]), points[0], points[-1]


def rect_distance(rect, p):
    """Distance from p to the border of rect."""
    if rect.contains(p):
        return min(p.x() - rect.left(), rect.right() - p.x(), p.y() - rect.top(), rect.bottom() - p.y())
    dx = max(rect.left() - p.x(), 0.0, p.x() - rect.right())
    dy = max(rect.top() - p.y(), 0.0, p.y() - rect.bottom())
    return math.hypot(dx, dy)


def pill_distance(rect, p):
    """Distance from p to the outline of the pill filling rect."""
    r = min(rect.width(), rect.height()) / 2.0
    c = rect.center()
    if rect.width() >= rect.height():
        x = min(max(p.x(), rect.left() + r), rect.right() - r)
        nearest = QPointF(x, c.y())
    else:
        y = min(max(p.y(), rect.top() + r), rect.bottom() - r)
        nearest = QPointF(c.x(), y)
    return abs(math.hypot(p.x() - nearest.x(), p.y() - nearest.y()) - r)


def circle_distance(rect, p):
    c = rect.center()
    return abs(math.hypot(p.x() - c.x(), p.y() - c.y()) - min(rect.width(), rect.height()) / 2.0)


def segment_distance(p, a, b):
    abx, aby = b.x() - a.x(), b.y() - a.y()
    t = max(0.0, min(1.0, ((p.x() - a.x()) * abx + (p.y() - a.y()) * aby) / (abx * abx + aby * aby)))
    return math.hypot(p.x() - (a.x() + abx * t), p.y() - (a.y() + aby * t))


def diamond_distance(rect, p):
    """Distance from p to the outline of the diamond inscribed in rect."""
    c = rect.center()
    tips = [QPointF(c.x(), rect.top()), QPointF(rect.right(), c.y()),
            QPointF(c.x(), rect.bottom()), QPointF(rect.left(), c.y())]
    return min(segment_distance(p, tips[i], tips[(i + 1) % 4]) for i in range(4))


DISTANCES = {"rect": rect_distance, "pill": pill_distance, "circle": circle_distance,
             "diamond": diamond_distance}


def outline_rect(node):
    """node's body in scene coordinates; a Dot cannot be resized, so getSize() can report 0 x 0."""
    rect = fa.node_rect(node)
    if rect.isEmpty():
        layout = shape_layout(fa.root_graph(), node)
        if layout is not None:
            rect = layout[1]
    return rect


def check_on_outline(point, node, body, what):
    rect = outline_rect(node)
    d = DISTANCES[body](rect, point)
    check(d <= OUTLINE_SLACK, "%s ends on %s's %s outline: %.2f from it (end %.1f, %.1f; body %r)"
          % (what, node.getScriptName(), body, d, point.x(), point.y(), rect))


def check_input_edge(dest, dest_body, source, source_body):
    what = "the pipe from %s into %s" % (source.getScriptName(), dest.getScriptName())
    ends = edge_ends(dest, 0)
    require(ends is not None, "%s is laid out" % what)
    is_pipe, visible, source_end, node_end = ends
    check(visible, "%s is drawn" % what)
    check_on_outline(node_end, dest, dest_body, what)
    # A straight edge is laid from its source's anchor, which the source item covers.
    if is_pipe:
        check_on_outline(source_end, source, source_body, what)
    else:
        report("NOTE %s is straight; only its node end is checked" % what)


def shot_on(graph, node, name):
    graph.resetTransform()
    graph.scale(SHOT_ZOOM, SHOT_ZOOM)
    graph.centerOn(fa.node_centre(node))
    QApplication.processEvents()
    yield ("sleep", fa.SETTLE_MS)
    gt.shot(name)


def check_switch_placement(graph, switch, source, output, placement, value):
    gt.section("switch icon " + placement)
    set_pref(ICON_PLACEMENT_PREF, value)
    ok = yield ("until", lambda: (shape_layout(graph, switch) or ("",))[0] == placement, 5.0)
    require(ok, "the Switch is restyled to the %s icon placement (got %r)" % (placement, shape_layout(graph, switch)))
    yield ("sleep", fa.SETTLE_MS)
    area, body, icon_shown, icon, label = shape_layout(graph, switch)
    what = "with the %s placement, " % placement
    node_body = fa.node_rect(switch)
    check(near(body.width(), node_body.width()) and near(body.height(), node_body.height()),
          what + "the Switch's size is its body's: %r against %r" % (node_body, body))
    c = body.center()
    check(near(label.center().y(), c.y()), what + "the label is centred on the body's height: %r in %r" % (label, body))
    if placement == "centred":
        check(icon_shown, what + "the plug-in icon is shown")
        check(near(icon.center().x(), c.x()) and near(icon.center().y(), c.y()),
              what + "the icon is in the middle of the body: %r in %r" % (icon, body))
        check(diamond_holds(body, icon), what + "the diamond holds the icon: %r in %r" % (icon, body))
        check(label.left() >= body.right(), what + "the label is right of the body: %r beside %r" % (label, body))
    elif placement == "beside":
        check(icon_shown, what + "the plug-in icon is shown")
        check(icon.right() <= body.left() + body.width() / 2.0, what + "the icon is left of the body's middle: %r beside %r" % (icon, body))
        # Unconnected left-side inputs point straight left from the middle, so the icon keeps below it.
        check(icon.top() >= c.y(), what + "the icon is below the body's middle: %r beside %r" % (icon, body))
        check(not diamond_holds(body, QRectF(icon.topRight(), icon.topRight())),
              what + "the icon is outside the diamond: %r beside %r" % (icon, body))
        check(near(label.center().x(), c.x()), what + "the label is in the middle of the body: %r in %r" % (label, body))
        check(diamond_holds(body, label), what + "the diamond holds the label: %r in %r" % (label, body))
    else:
        check(not icon_shown, what + "the Switch shows no plug-in icon")
        check(near(label.center().x(), c.x()), what + "the label is in the middle of the body: %r in %r" % (label, body))
        check(diamond_holds(body, label), what + "the diamond holds the label: %r in %r" % (label, body))
    check_input_edge(switch, "diamond", source, "rect")
    check_input_edge(output, "rect", switch, "diamond")
    if placement != "none":
        yield from shot_on(graph, switch, "m1077-switch-%s.png" % placement)


def diamond_holds(body, rect):
    """Whether every corner of rect lies in the diamond inscribed in body, within OUTLINE_SLACK."""
    c = body.center()
    hw, hh = body.width() / 2.0, body.height() / 2.0
    for p in (rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()):
        if abs(p.x() - c.x()) / hw + abs(p.y() - c.y()) / hh > 1.0 + OUTLINE_SLACK / min(hw, hh):
            return False
    return True


def colour_distance(a, b):
    return abs(a.red() - b.red()) + abs(a.green() - b.green()) + abs(a.blue() - b.blue())


def sample(graph, image, scene_point):
    x, y = gt.to_device(graph, image, scene_point.x(), scene_point.y())
    return gt.pixel(image, int(math.floor(x)), int(math.floor(y)))


def check_low_detail_diamond(graph, switch):
    gt.section("switch low detail")
    body = shape_layout(graph, switch)[1]
    zoom = LOW_DETAIL_TEXT_HEIGHT_PX / QFontMetrics(QApplication.font()).height() * LOW_DETAIL_FACTOR
    report("NOTE low detail at zoom %.3f" % zoom)
    graph.resetTransform()
    graph.scale(zoom, zoom)
    graph.centerOn(body.center())
    graph.viewport().update()
    yield ("sleep", fa.SETTLE_MS)
    for selected in (False, True):
        if selected:
            fa.select(switch)
        else:
            fa.select()
        graph.viewport().update()
        yield ("sleep", fa.SETTLE_MS)
        image = gt.grab_view(graph)
        what = "zoomed out, %s Switch" % ("the selected" if selected else "the")
        background = sample(graph, image, QPointF(body.left() - body.width(), body.center().y()))
        centre = sample(graph, image, body.center())
        require(background is not None and centre is not None, what + ": the samples fall in the view")
        check(colour_distance(centre, background) > COLOUR_TOLERANCE,
              what + " is drawn: centre %s against background %s" % (centre.name(), background.name()))
        dx, dy = body.width() * CORNER_SAMPLE, body.height() * CORNER_SAMPLE
        corners = (QPointF(body.left() + dx, body.top() + dy), QPointF(body.right() - dx, body.top() + dy),
                   QPointF(body.left() + dx, body.bottom() - dy), QPointF(body.right() - dx, body.bottom() - dy))
        for p in corners:
            c = sample(graph, image, p)
            check(c is not None and colour_distance(c, background) <= COLOUR_TOLERANCE,
                  what + " leaves its rect's corner empty, as a diamond does, at (%.1f, %.1f): %s against %s"
                  % (p.x(), p.y(), c.name() if c else None, background.name()))
        if selected:
            gt.shot("m1077-switch-low-detail.png")
    fa.select()


def check_output_nub(graph):
    gt.section("switch output nub")
    set_pref(OUTPUT_STYLE_PREF, OUTPUT_STYLE_NUB)
    lone = fa.create("Switch", 900, 700)
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)
    layout = shape_layout(graph, lone)
    require(layout is not None, "the lone Switch reports its layout")
    body = layout[1]
    radius = settings.getParam(OUTPUT_STUB_LENGTH_PREF).getValue() * NUB_RADIUS_PER_STUB_LENGTH
    tip = QPointF(body.center().x(), body.bottom())
    graph.resetTransform()
    graph.scale(SHOT_ZOOM, SHOT_ZOOM)
    graph.centerOn(tip)
    graph.viewport().update()
    yield ("sleep", fa.SETTLE_MS)
    image = gt.grab_view(graph)
    background = sample(graph, image, QPointF(body.left() - body.width(), body.center().y()))
    below = sample(graph, image, tip + QPointF(0.0, radius * 0.5))
    require(background is not None and below is not None, "the nub samples fall in the view")
    check(colour_distance(below, background) > COLOUR_TOLERANCE,
          "the nub shows below the Switch's tip: %s against %s" % (below.name(), background.name()))
    # Just above the tip and clear of the slanted outline: background were the nub only its lower half.
    rise = radius * 0.15
    outside = rise * (body.width() / body.height()) + 2.0
    inside = math.sqrt(0.7) * radius
    require(outside < inside, "the nub (radius %.1f) reaches past the diamond's sides above its tip" % radius)
    for side in (-1.0, 1.0):
        p = tip + QPointF(side * (outside + inside) / 2.0, -rise)
        c = sample(graph, image, p)
        check(c is not None and colour_distance(c, below) <= COLOUR_TOLERANCE,
              "the nub is a whole disc: its upper half shows beside the tip at (%.1f, %.1f): %s against %s"
              % (p.x(), p.y(), c.name() if c else None, below.name()))
    gt.shot("m1077-switch-output.png")


def run_steps():
    yield from fa.wait_for_graph()
    app = fa.natron_app()
    set_pref(GEOMETRY_STYLE_PREF, STYLE_VERTICAL)

    gt.section("setup")
    constant = fa.create("Constant", 0, 0)
    dot = fa.create(fa.DOT_ID, 40, 220)
    grade = fa.create("Grade", 0, 400)
    require(dot.connectInput(0, constant), "the Constant feeds the Dot")
    require(grade.connectInput(0, dot), "the Dot feeds the Grade")
    backdrop = fa.create("Backdrop", -700, -200)
    backdrop.setSize(300, 200)
    primitive = fa.create("GeoPrimitive", 1200, 0)
    subdivide = fa.create("GeoSubdivide", 1200, 250)
    require(subdivide.connectInput(0, primitive), "the GeoPrimitive feeds the GeoSubdivide")
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)

    anchor = yield from fa.create_anchor_on(constant, ANCHOR_NAME)
    anchor.setPosition(500, 0)
    links = fa.links_of(ANCHOR_NAME)
    require(len(links) == 1, "one link was made with the anchor (found %d)" % len(links))
    link = links[0]
    link.setPosition(500, 400)
    after_link = fa.create("Grade", 500, 600)
    require(after_link.connectInput(0, link), "the link feeds a Grade")

    fa.select(grade)
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "createLocalLink")
    ok = yield ("until", lambda: len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    require(ok, "Create Local Link made a Local Link")
    local = fa.children(fa.LOCAL_LINK_ID)[0]
    local.setPosition(-60, 650)
    after_local = fa.create("Grade", -60, 850)
    require(after_local.connectInput(0, local), "the Local Link feeds a Grade")
    fa.select()
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)

    graph = fa.root_graph()
    expected = [(constant, "classic"), (dot, "dot"), (backdrop, "backdrop"), (primitive, "vertical"),
                (anchor, "anchor"), (link, "link"), (local, "link")]
    for node, style in expected:
        got = item_style(graph, node)
        check(got == style, "%s is drawn as a %s tile (got %r)" % (node.getScriptName(), style, got))

    gt.section("plug-in icons")
    for node in (anchor, link, local):
        check(not plugin_icon_shown(node), "%s's tile has no plug-in icon" % node.getScriptName())
    check(plugin_icon_shown(constant), "the classic Constant tile keeps its plug-in icon")

    gt.section("pipe ends")
    check_input_edge(dot, "circle", constant, "rect")
    check_input_edge(grade, "rect", dot, "circle")
    check_input_edge(anchor, "pill", constant, "rect")
    check_input_edge(after_link, "rect", link, "pill")
    check_input_edge(after_local, "rect", local, "pill")

    gt.section("switch")
    switch_source = fa.create("Constant", 900, 0)
    switch = fa.create("Switch", 900, 220)
    switch_out = fa.create("Grade", 900, 440)
    require(switch.connectInput(0, switch_source), "the Constant feeds the Switch")
    require(switch_out.connectInput(0, switch), "the Switch feeds a Grade")
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)
    check(item_style(graph, switch) == "classic", "the Switch uses the classic item (got %r)" % item_style(graph, switch))
    check(body_kind(graph, switch) == "path", "the Switch body is a path (got %r)" % body_kind(graph, switch))
    check(body_kind(graph, switch_source) == "rect", "the Constant body is a rect (got %r)" % body_kind(graph, switch_source))
    for placement, value in ICON_PLACEMENTS:
        yield from check_switch_placement(graph, switch, switch_source, switch_out, placement, value)
    yield from check_low_detail_diamond(graph, switch)
    yield from check_output_nub(graph)

    gt.section("shots")
    for node, kind in ((constant, "classic"), (dot, "dot"), (backdrop, "backdrop"), (primitive, "vertical"),
                       (anchor, "anchor"), (link, "link"), (local, "locallink")):
        yield from shot_on(graph, node, "m1077-%s.png" % kind)

    gt.section("ports")
    import port_graph_util as pg
    import shader_graph_util as sg
    builder = fa.create(BUILDER, 1600, 0)
    shader = app.createNode(SHADER, -1, builder, fa.props())
    require(shader is not None, "create a %s in the builder" % SHADER, gt.plugin_problem(SHADER))
    shader.setPosition(0, 0)
    inner = yield from pg.show_builder(app, builder)
    hold(inner)
    yield ("sleep", fa.SETTLE_MS)
    check(item_style(inner, shader) == "ports", "the shader is drawn as a ports tile (got %r)" % item_style(inner, shader))
    yield from shot_on(inner, shader, "m1077-ports.png")
    require(sg.show_root_graph(app) is not None, "the main graph is shown again")


def steps():
    try:
        yield from run_steps()
    finally:
        restore_prefs()


fa.start(steps())
