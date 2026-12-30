"""Helpers the port graph GUI scripts share: the items a port node draws, mouse events sent to a
graph's viewport, where a pipe ends, the Edit menu's undo and redo, a graph's context menu, and saving and reloading
the project. Scene items are read through the graph's scene() and never walked up with
parentItem().
"""
from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QEvent, QMetaObject, QPointF, Qt, QTimer
from PySide6.QtGui import QMouseEvent
from PySide6.QtWidgets import QApplication

import NatronGui
import guitest as gt
import shader_graph_util as sg

DRAG_STEPS = 8
SETTLE_MS = 500
LOAD_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 10.0
FOLDS = ("all", "connected", "header")
PIPE_TOLERANCE = 1.5


def full_name(builder, node):
    return "%s.%s" % (builder.getScriptName(), node.getScriptName())


def items(graph, side, name, visible_only=True):
    """The items of the side ("input", "output", "group", "fold") of the node named name."""
    return [item for item in graph.scene().items()
            if item.data(0) == side and item.data(2) == name and (item.isVisible() or not visible_only)]


def item_named(graph, side, name, port):
    found = [item for item in items(graph, side, name) if item.data(1) == port]
    return found[0] if found else None


def names(graph, side, name):
    """The names of the visible items of side, top to bottom."""
    found = items(graph, side, name)
    found.sort(key=lambda item: item.scenePos().y())
    return [item.data(1) for item in found]


def pipe_end(graph, node, attribute):
    """Where the drawn pipe into node's port attribute ends, in scene coordinates, or None."""
    end = QMetaObject.invokeMethod(graph, "portPipeEnd", Qt.DirectConnection, Q_RETURN_ARG("QVariantList"),
                                   Q_ARG(str, node.getScriptName()), Q_ARG(str, attribute))
    return QPointF(end[0], end[1]) if end else None


def near(a, b, tolerance=PIPE_TOLERANCE):
    return abs(a.x() - b.x()) <= tolerance and abs(a.y() - b.y()) <= tolerance


def view_point(graph, item):
    return QPointF(graph.mapFromScene(item.sceneBoundingRect().center()))


def send(graph, etype, pos, button, buttons):
    QApplication.sendEvent(graph.viewport(), QMouseEvent(etype, QPointF(pos), graph.viewport().mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier))
    QApplication.processEvents()


def press(graph, pos):
    send(graph, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
    send(graph, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)


def move_to(graph, start, end, buttons=Qt.LeftButton):
    start, end = QPointF(start), QPointF(end)
    for i in range(1, DRAG_STEPS + 1):
        send(graph, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, buttons)


def release(graph, pos):
    send(graph, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)


def click(graph, pos):
    press(graph, pos)
    release(graph, pos)


def edit_action(prefix):
    win = sg.main_window()
    if win is None or win.menuBar() is None:
        return None
    for act in win.menuBar().actions():
        menu = gt.menu_of(act)
        if menu is not None and act.text().lower().startswith("edit"):
            for a in menu.actions():
                if a.text().replace("&", "").lower().startswith(prefix):
                    return a
    return None


def trigger_edit(prefix):
    """Triggers the Edit menu's action whose text starts with prefix; returns that text."""
    action = edit_action(prefix)
    gt.require(action is not None and action.isEnabled(), "an enabled %s action is in the Edit menu" % prefix)
    text = action.text()
    action.trigger()
    QApplication.processEvents()
    return text


def context_menu_choose(graph, pos, menu_name, action_name):
    """Right-clicks the graph at pos and triggers the action named action_name in the submenu
    named menu_name, or in the menu itself when menu_name is None. A generator for gt.run(); returns whether the action was there."""
    state = {}

    def open_menu():
        send(graph, QEvent.MouseButtonPress, pos, Qt.RightButton, Qt.RightButton)
        state["closed"] = True

    QTimer.singleShot(0, open_menu)
    ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
    if not ok:
        return False
    popup = QApplication.activePopupWidget()
    found = False
    for owner in popup.actions():
        if menu_name is None:
            if owner.objectName() == action_name:
                owner.trigger()
                found = True
            continue
        if owner.objectName() != menu_name:
            continue
        submenu = gt.menu_of(owner)
        for action in (submenu.actions() if submenu is not None else []):
            if action.objectName() == action_name:
                action.trigger()
                found = True
    popup.close()
    yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
    send(graph, QEvent.MouseButtonRelease, pos, Qt.RightButton, Qt.NoButton)
    yield ("sleep", SETTLE_MS)
    return found


def save_and_reload(app, path, builder_name):
    """Saves the project to path, resets and loads it again. A generator for gt.run(); returns the
    (GuiApp, builder) once it is back. loadProject() hands back a plain engine App, which has no
    getTabWidget, so the GuiApp is looked up again from its id. Node wrappers taken before the call point at deleted nodes afterwards
    and segfault on any method call, so read their script names first."""
    gt.require(app.saveProjectAs(path), "saved the project to " + path)
    reset, asked = sg.answering(app.resetProject)
    gt.require(reset, "reset the project")
    yield ("sleep", SETTLE_MS)
    host, asked = sg.answering(lambda: app.loadProject(path))
    gt.require(host is not None, "loaded " + path)
    host = NatronGui.natron.getGuiInstance(host.getAppID())
    gt.require(host is not None, "the loaded project has a GUI app")
    ok = yield ("until", lambda: host.getNode(builder_name) is not None, LOAD_TIMEOUT_S)
    gt.require(ok, "the builder is back after loading " + path)
    yield ("sleep", SETTLE_MS)
    return host, host.getNode(builder_name)


def show_builder(app, builder):
    """Opens the builder's graph and returns it. A generator for gt.run()."""
    gt.require(sg.open_graph(app, builder), "the builder's graph has a tab")
    ok = yield ("until", lambda: sg.graph_of(builder) is not None and sg.graph_of(builder).isVisible(), POLL_TIMEOUT_S)
    gt.require(ok, "the builder's graph is shown")
    return sg.graph_of(builder)


def frame(graph, node):
    x, y = node.getPosition()[0:2]
    w, h = node.getSize()[0:2]
    graph.centerOn(QPointF(x + w / 2.0, y + h / 2.0))
    QApplication.processEvents()
