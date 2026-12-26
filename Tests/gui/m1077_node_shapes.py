"""A GUI test of the node shapes: Anchor, Link and Local Link tiles carry no plug-in icon, and pipes
end on the outline of the body they meet, whether that body is a pill (Anchor, Link, Local Link), a
circle (Dot), a diamond (Switch) or a rect (classic). One screenshot is saved per tile kind.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m1077-shapes/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m1077_node_shapes.py <AppImage or build/fast/App/Natron>'

Shots: m1077-classic.png, m1077-dot.png, m1077-backdrop.png, m1077-vertical.png, m1077-ports.png,
m1077-anchor.png, m1077-link.png, m1077-locallink.png, m1077-switch.png.
"""
import math
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import NatronEngine
from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QPointF, Qt
from PySide6.QtWidgets import QApplication

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

ANCHOR_NAME = "ShapeAnchor"
SHADER = "cycles_math"
BUILDER = "USDMaterialBuilder"
GEOMETRY_STYLE_PREF = "geometryNodeStyle"
STYLE_VERTICAL = 1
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


def check_on_outline(point, node, body, what):
    rect = fa.node_rect(node)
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


def steps():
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
    check(not plugin_icon_shown(switch), "the Switch tile has no plug-in icon")
    switch_rect = fa.node_rect(switch)
    classic_rect = fa.node_rect(switch_source)
    check(switch_rect.width() > classic_rect.width() and switch_rect.height() > classic_rect.height(),
          "the Switch is larger than a classic tile to hold its label: %r against %r" % (switch_rect, classic_rect))
    check_input_edge(switch, "diamond", switch_source, "rect")
    check_input_edge(switch_out, "rect", switch, "diamond")

    gt.section("shots")
    for node, kind in ((constant, "classic"), (dot, "dot"), (backdrop, "backdrop"), (primitive, "vertical"),
                       (anchor, "anchor"), (link, "link"), (local, "locallink")):
        yield from shot_on(graph, node, "m1077-%s.png" % kind)
    yield from shot_on(graph, switch, "m1077-switch.png")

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
    restore_prefs()


fa.start(steps())
