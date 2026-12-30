"""A GUI test of locked link inputs: a Link's and a Local Link's input follows the node it names, so
no user gesture rewires it. Picking up the pipe's arrowhead and dropping it elsewhere, dropping
another node's output stub on the link, a Ctrl cut line across the pipe, dragging a node onto the
pipe to splice it in, Extract on the link's source or on the link's anchor, and Python
connectInput/disconnectInput all leave the input as it was and add no undo entry. The anchor commands
still rewire it: renaming the anchor keeps the link on it, and a new Local Link is made by Create
Local Link. A script may still wire a new, unwired Link to an anchor and a new Local Link to a node.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-locked/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_locked_link_input.py <AppImage or build/fast/App/Natron>'

Drags are synthetic QMouseEvents sent to the NodeGraph's viewport, as in Tests/gui/connection_cycle.py.
Shots: f53_locked_link.png.
"""
import os
import sys
import warnings

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
from PySide6.QtGui import QCursor, QMouseEvent
from PySide6.QtWidgets import QApplication, QDialogButtonBox

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

DRAG_STEPS = 8
GAP = 300.0
COLUMN = 400.0
OUTPUT_STUB_PRESS = 6.0


def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
    QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), QPointF(widget.mapToGlobal(QPointF(pos).toPoint())),
                                               button, buttons, modifiers))
    QApplication.processEvents()


def drag(widget, start, end, modifiers=Qt.NoModifier):
    start, end = QPointF(start), QPointF(end)
    send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton, modifiers)
    send_mouse(widget, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
    for i in range(1, DRAG_STEPS + 1):
        send_mouse(widget, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton, modifiers)
    QCursor.setPos(widget.mapToGlobal(end.toPoint()))
    QApplication.processEvents()
    send_mouse(widget, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, modifiers)


def click(widget, pos):
    send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
    send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
    send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)


def to_vp(graph, x, y):
    return QPointF(graph.mapFromScene(QPointF(x, y)))


def below(top, plugin_id):
    r = fa.node_rect(top)
    node = fa.create(plugin_id, r.x(), r.y())
    w = fa.node_rect(node).width()
    node.setPosition(r.center().x() - w / 2.0, r.bottom() + GAP)
    return node


def pipe_point(source, dst, fraction):
    """A point a fraction of the way down the straight pipe from source's bottom to dst's top."""
    s, d = fa.node_rect(source), fa.node_rect(dst)
    return (d.center().x(), s.bottom() + (d.top() - s.bottom()) * fraction)


def show(graph, nodes):
    rects = [fa.node_rect(n) for n in nodes]
    graph.resetTransform()
    for _ in range(3):
        QApplication.processEvents()
        graph.centerOn((min(r.left() for r in rects) + max(r.right() for r in rects)) / 2.0,
                       (min(r.top() for r in rects) + max(r.bottom() for r in rects)) / 2.0)
    QApplication.processEvents()


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()
    graph = fa.root_graph()

    gt.section("setup")
    plate = fa.create("Constant", 0, 0)
    other = fa.create("Constant", COLUMN, 0)
    loose = fa.create("Blur", 2 * COLUMN, 0)
    anchor = yield from fa.create_anchor_on(plate, "Plate")
    link = fa.links_of("Plate")
    require(len(link) == 1, "the anchor came with one link")
    link = link[0]
    r = fa.node_rect(anchor)
    link.setPosition(r.x(), r.bottom() + GAP)
    fa.select(plate)
    yield from fa.activate()
    QMetaObject.invokeMethod(graph, "createLocalLink")
    ok = yield ("until", lambda: len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    require(ok, "Create Local Link made a Local Link")
    local = fa.children(fa.LOCAL_LINK_ID)[0]
    require(fa.input_name(local) == plate.getScriptName(), "the Local Link shows the Constant")
    pr = fa.node_rect(plate)
    local.setPosition(pr.center().x() - fa.node_rect(local).width() / 2.0 - COLUMN, pr.bottom() + GAP)
    gt.close_all_panels()
    fa.select()
    nodes = [plate, other, loose, anchor, link, local]
    show(graph, nodes)
    yield ("sleep", fa.SETTLE_MS)
    gt.shot("f53_locked_link.png")

    locked = ((link, anchor, "the Link"), (local, plate, "the Local Link"))

    def unchanged(what, before_undo):
        for node, source, name in locked:
            check(fa.input_name(node) == source.getScriptName(),
                  "%s: %s still shows %s (shows %r)" % (what, name, source.getScriptName(), fa.input_name(node)))
        check(fa.undo_text() == before_undo, "%s: no undo entry was added (%r, was %r)" % (what, fa.undo_text(), before_undo))

    vp = graph.viewport()
    for node, source, name in locked:
        gt.section("%s: arrowhead picked up" % name)
        fa.select(node)
        yield from fa.activate()
        show(graph, nodes)
        before = fa.undo_text()
        head = pipe_point(source, node, 0.8)
        click(vp, to_vp(graph, *head))
        yield ("sleep", fa.SETTLE_MS)
        target = to_vp(graph, fa.node_centre(other).x(), fa.node_centre(other).y())
        send_mouse(vp, QEvent.MouseMove, target, Qt.NoButton, Qt.NoButton)
        click(vp, target)
        yield ("sleep", fa.SETTLE_MS)
        unchanged("%s arrowhead moved onto another Constant" % name, before)
        fa.press(Qt.Key_Escape)

        gt.section("%s: arrowhead dragged away" % name)
        fa.select(node)
        yield from fa.activate()
        before = fa.undo_text()
        drag(vp, to_vp(graph, *head), to_vp(graph, head[0] + 250, head[1] + 150))
        yield ("sleep", fa.SETTLE_MS)
        unchanged("%s arrowhead dragged to empty canvas" % name, before)

        gt.section("%s: output stub dropped on it" % name)
        fa.select()
        yield from fa.activate()
        before = fa.undo_text()
        o = fa.node_rect(other)
        drag(vp, to_vp(graph, o.center().x(), o.bottom() + OUTPUT_STUB_PRESS), to_vp(graph, fa.node_centre(node).x(), fa.node_centre(node).y()))
        yield ("sleep", fa.SETTLE_MS)
        unchanged("another Constant's output dropped on %s" % name, before)
        fa.press(Qt.Key_Escape)

        gt.section("%s: cut line" % name)
        fa.select(node)
        yield from fa.activate()
        before = fa.undo_text()
        mid = pipe_point(source, node, 0.5)
        drag(vp, to_vp(graph, mid[0] - 120, mid[1]), to_vp(graph, mid[0] + 120, mid[1]), Qt.ControlModifier)
        yield ("sleep", fa.SETTLE_MS)
        unchanged("a cut across %s's pipe" % name, before)

        gt.section("%s: splice" % name)
        fa.select(loose)
        yield from fa.activate()
        before = fa.undo_text()
        start = fa.node_centre(loose)
        drag(vp, to_vp(graph, start.x(), start.y()), to_vp(graph, *mid))
        yield ("sleep", fa.SETTLE_MS)
        check(loose.getInput(0) is None, "%s: the dragged Blur was not spliced in (input %r)" % (name, fa.input_name(loose)))
        for n, s, label in locked:
            check(fa.input_name(n) == s.getScriptName(), "%s splice: %s still shows %s" % (name, label, s.getScriptName()))
        if fa.undo_text() != before:
            fa.undo()
            yield ("sleep", fa.SETTLE_MS)
        loose.setPosition(2 * COLUMN, 0)
        show(graph, nodes)

        gt.section("%s: Python" % name)
        before = fa.undo_text()
        with warnings.catch_warnings(record=True) as caught:
            warnings.simplefilter("always")
            connected = node.connectInput(0, other)
            node.disconnectInput(0)
        check(not connected, "%s: connectInput refuses (returned %r)" % (name, connected))
        check(any(issubclass(w.category, RuntimeWarning) for w in caught),
              "%s: Python is told why (warnings %r)" % (name, [str(w.message) for w in caught]))
        unchanged("Python connectInput/disconnectInput on %s" % name, before)

    gt.section("Extract")
    for picked, what in (((anchor,), "the anchor"), ((plate,), "the Local Link's source"), ((plate, anchor), "the source and its anchor")):
        fa.select(*picked)
        yield from fa.activate()
        before = fa.undo_text()
        QMetaObject.invokeMethod(graph, "extractSelectedNode")
        yield ("sleep", fa.SETTLE_MS)
        unchanged("Extract of %s" % what, before)
        check(fa.input_name(anchor) == plate.getScriptName(), "Extract of %s: the anchor keeps its source" % what)
    fa.select()

    gt.section("Python wires a new link")
    fresh = fa.create(fa.LINK_ID, 3 * COLUMN, 0)
    with warnings.catch_warnings(record=True):
        warnings.simplefilter("always")
        check(not fresh.connectInput(0, other), "a new Link is not wired to a node that is not an anchor")
        check(fresh.connectInput(0, anchor), "a new Link is wired to an anchor")
        check(not fresh.connectInput(0, other), "once wired, it is locked")
    check(fa.input_name(fresh) == anchor.getScriptName(), "the new Link shows the anchor (shows %r)" % (fa.input_name(fresh),))
    fresh_local = fa.create(fa.LOCAL_LINK_ID, 4 * COLUMN, 0)
    check(fresh_local.connectInput(0, other), "a new Local Link is wired to a node")
    with warnings.catch_warnings(record=True):
        warnings.simplefilter("always")
        check(not fresh_local.connectInput(0, plate), "once wired, it is locked")
    check(fa.input_name(fresh_local) == other.getScriptName(), "the new Local Link shows that node")

    gt.section("anchor commands still rewire")
    fa.select(anchor)
    yield from fa.activate()
    QMetaObject.invokeMethod(graph, "createAnchor")
    ok = yield ("until", lambda: fa.find_dialog("Edit Anchor") is not None, 5.0)
    require(ok, "the 'Edit Anchor' dialog opens")
    fa.dialog_field("Edit Anchor").setText("Hero")
    QApplication.processEvents()
    fa.dialog_press("Edit Anchor", QDialogButtonBox.Ok)
    ok = yield ("until", lambda: app.getNode("Hero") is not None, 5.0)
    check(ok, "the anchor is renamed")
    check(fa.input_name(link) == "Hero", "the Link still shows the renamed anchor (shows %r)" % (fa.input_name(link),))
    hero_links = len(fa.links_of("Hero"))
    fa.select(app.getNode("Hero"))
    yield from fa.activate()
    QMetaObject.invokeMethod(graph, "createAnchorLink")
    ok = yield ("until", lambda: len(fa.links_of("Hero")) == hero_links + 1, 5.0)
    check(ok, "Create Link makes another link to the anchor")
    for n in fa.links_of("Hero"):
        check(fa.input_name(n) == "Hero", "%s shows the anchor" % n.getScriptName())
    report("NOTE links %r" % ([n.getScriptName() for n in fa.links_of("Hero")],))


fa.start(steps())
