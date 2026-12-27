"""Framing the main node graph for screenshots: nodes shown whole, with their names, ports, badges
and message captions, and clear of the navigator in the corner. save_nodes() fails the test when
what it is about to save is cut off or covered.
"""
import contextlib
import os

from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, QRectF, Qt
from PySide6.QtGui import QTransform
from PySide6.QtWidgets import QApplication, QSplitter

import guitest as gt

# The navigator's share of the graph's width and of its height.
NAVIGATOR_SHARE = 0.2
# All in viewport pixels.
NAVIGATOR_BORDER = 3.0
FRAME_MARGIN = 6.0
CROP_PADDING = 50.0
# How far below a node, in scene units, its message caption may start.
CAPTION_REACH = 30.0


def _node_hook(graph, method, node):
    return QMetaObject.invokeMethod(graph, method, Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                    Q_ARG(str, node.getScriptName())) or []


def node_rect(graph, node):
    """The scene rect of everything drawn for node, its pipes excepted."""
    # The item's position, not the node's, so that a node being dragged is where it is drawn.
    state = _node_hook(graph, "nodeItemState", node)
    gt.require(len(state) == 4, "%s has an item in the graph" % node.getScriptName())
    w, h = node.getSize()[0:2]
    rect = QRectF(float(state[1]), float(state[2]), w, h)
    for r in _node_hook(graph, "nodeDecorationRects", node):
        if bool(r[1]):
            rect = rect.united(QRectF(*[float(v) for v in r[2:6]]))
    reach = rect.adjusted(-1.0, 0.0, 0.0, CAPTION_REACH)
    for item in graph.items():
        try:
            if str(item.data(0)) == "nodeMessageCaption" and item.isVisible():
                caption = item.sceneBoundingRect()
                if reach.contains(caption.topLeft()):
                    rect = rect.united(caption)
        except RuntimeError:
            continue
    return rect


def nodes_rect(graph, nodes):
    rect = QRectF()
    for node in nodes:
        rect = rect.united(node_rect(graph, node))
    return rect


def open_areas(graph):
    """The viewport above the navigator, and left of it. The navigator counts even while hidden."""
    vp = graph.viewport()
    right = vp.width() - NAVIGATOR_SHARE * graph.width() - NAVIGATOR_BORDER
    bottom = vp.height() - NAVIGATOR_SHARE * graph.height() - NAVIGATOR_BORDER
    return [QRectF(0.0, 0.0, vp.width(), bottom), QRectF(0.0, 0.0, right, vp.height())]


def frame(graph, nodes, max_zoom):
    """Centres nodes in the open area that shows them largest, at max_zoom or less."""
    rect = nodes_rect(graph, nodes)
    zoom, room = 0.0, None
    for area in open_areas(graph):
        inner = area.adjusted(FRAME_MARGIN, FRAME_MARGIN, -FRAME_MARGIN, -FRAME_MARGIN)
        fits = min(max_zoom, inner.width() / rect.width(), inner.height() / rect.height())
        if fits > zoom:
            zoom, room = fits, inner
    gt.require(room is not None, "the node graph is large enough to show nodes")
    graph.resetTransform()
    graph.scale(zoom, zoom)
    middle = QRectF(graph.viewport().rect()).center()
    graph.centerOn(rect.center() + (middle - room.center()) / zoom)
    graph.viewport().update()
    QApplication.processEvents()


@contextlib.contextmanager
def framed(graph, nodes, max_zoom):
    """Frames nodes for the block, then puts the view back exactly, as a drag in progress needs."""
    transform = QTransform(graph.transform())
    bars = (graph.horizontalScrollBar(), graph.verticalScrollBar())
    values = [bar.value() for bar in bars]
    frame(graph, nodes, max_zoom)
    try:
        yield
    finally:
        graph.setTransform(transform)
        for bar, value in zip(bars, values):
            bar.setValue(value)
        QApplication.processEvents()


def open_area_of(graph, scene_rect):
    """The open area scene_rect lies wholly inside, None when it is cut off or may be covered."""
    shown = graph.viewportTransform().mapRect(scene_rect)
    return next((area for area in open_areas(graph) if area.contains(shown)), None)


def check_in_view(graph, nodes, case):
    """Every one of nodes is drawn whole and clear of the navigator."""
    hidden = [n.getScriptName() for n in nodes if open_area_of(graph, node_rect(graph, n)) is None]
    return gt.check(not hidden, "%s: every node is wholly in view and clear of the navigator (hidden %r)" % (case, hidden))


def save_nodes(graph, nodes, name):
    """Checks that nodes are in view, then saves the part of the graph around them as name."""
    QApplication.processEvents()
    check_in_view(graph, nodes, name)
    rect = nodes_rect(graph, nodes)
    area = open_area_of(graph, rect) or QRectF(graph.viewport().rect())
    shown = graph.viewportTransform().mapRect(rect)
    crop = shown.adjusted(-CROP_PADDING, -CROP_PADDING, CROP_PADDING, CROP_PADDING).intersected(area).toRect()
    path = os.path.join(gt.OUT, name)
    gt.report(("SHOT " if graph.viewport().grab(crop).save(path) else "NOTE could not save ") + path)


def enlarge_graph_pane(graph):
    """Gives the graph's pane all of its column, which it shares with the viewer, and returns what
    restore_graph_pane() needs to put the layout back.

    The other panes in the column are hidden rather than shrunk: the viewer pane's toolbars give it
    a minimum height that leaves the graph a strip whatever sizes the splitter is handed."""
    saved = []
    child = graph
    while child is not None:
        parent = child.parentWidget()
        if isinstance(parent, QSplitter) and parent.orientation() == Qt.Vertical:
            panes = [parent.widget(i) for i in range(parent.count())]
            panes = [p for p in panes if p is not child and p.isVisible()]
            saved.append((parent, parent.sizes(), panes))
            for pane in panes:
                pane.hide()
        child = parent
    QApplication.processEvents()
    return saved


def restore_graph_pane(saved):
    for splitter, sizes, panes in reversed(saved):
        for pane in panes:
            pane.show()
        splitter.setSizes(sizes)
    QApplication.processEvents()
