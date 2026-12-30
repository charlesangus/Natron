"""Helpers shared by the Tests/gui/f53_*.py scripts, which drive anchors, links and Local Links in
the node graph. Widgets are looked up again on every call, so no PySide wrapper of a dialog's child
outlives its dialog's wrapper."""
import os
import traceback

from PySide6.QtCore import QEvent, QMetaObject, QRectF, Qt
from PySide6.QtGui import QKeyEvent
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QDialog, QDialogButtonBox, QLineEdit, QMainWindow

import NatronEngine
import NatronGui

import guitest as gt
from guitest import require

POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0

ANCHOR_ID = "fr.inria.built-in.Anchor"
LINK_ID = "fr.inria.built-in.Link"
LOCAL_LINK_ID = "fr.inria.built-in.LocalLink"
DOT_ID = "Dot"

ANCHOR_MENU = "anchorTabMenu"
ANCHOR_MENU_FILTER = "anchorTabMenuFilter"
ANCHOR_MENU_LIST = "anchorTabMenuList"


def natron_app():
    return NatronGui.natron.getGuiInstance(0)


def start(steps, watchdog_s=280):
    """Runs the steps generator under a watchdog; a setup error ends the run as a failure."""
    import faulthandler
    try:
        watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
        faulthandler.dump_traceback_later(watchdog_s, exit=True, file=watchdog_file)
        gt.run(steps)
    except Exception:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()


def main_window():
    for w in QApplication.topLevelWidgets():
        if isinstance(w, QMainWindow) and w.isVisible() and gt.class_name(w) == "Gui":
            return w
    return None


def root_graph():
    graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
    return graphs[0] if graphs else None


def wait_for_graph():
    ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
    require(ok, "the node graph is up")
    gt.close_all_panels()
    yield ("sleep", SETTLE_MS)


def activate():
    """Typing into a panel or a dialog leaves the main window inactive, which drops shortcuts and
    graph clicks."""
    win = main_window()
    win.activateWindow()
    win.raise_()
    ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
    require(ok, "the main window is active")
    root_graph().setFocus()
    QApplication.processEvents()


def press(key, modifiers=Qt.NoModifier, widget=None):
    QTest.keyClick(widget if widget is not None else root_graph(), key, modifiers)
    QApplication.processEvents()


def send_key(widget, key, modifiers=Qt.NoModifier):
    QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, key, modifiers))
    QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, key, modifiers))
    QApplication.processEvents()


def edit_menu_action(prefix):
    win = main_window()
    for act in win.menuBar().actions():
        menu = gt.menu_of(act)
        if menu is not None and act.text().lower().startswith("edit"):
            for a in menu.actions():
                if a.text().lower().startswith(prefix):
                    return a
    return None


def undo_text():
    """The undo action's text, which names the newest undo entry."""
    a = edit_menu_action("undo")
    return (a.text(), a.isEnabled()) if a is not None else None


def undo():
    a = edit_menu_action("undo")
    require(a is not None and a.isEnabled(), "an enabled undo action is in the Edit menu")
    a.trigger()
    QApplication.processEvents()


def redo():
    a = edit_menu_action("redo")
    require(a is not None and a.isEnabled(), "an enabled redo action is in the Edit menu")
    a.trigger()
    QApplication.processEvents()


def props():
    return {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}


def create(plugin_id, x, y):
    node = natron_app().createNode(plugin_id, -1, None, props())
    require(node is not None, "create a " + plugin_id, gt.plugin_problem(plugin_id))
    node.setPosition(x, y)
    return node


def children(plugin_id):
    return [n for n in natron_app().getChildren() if n.getPluginID() == plugin_id]


def value(node, name):
    p = node.getParam(name)
    return p.getValue() if p is not None else None


def select(*nodes):
    app = natron_app()
    app.clearSelection()
    if nodes:
        app.setSelection(list(nodes))
    QApplication.processEvents()


def selected_names():
    return sorted(n.getScriptName() for n in natron_app().getSelectedNodes())


def input_name(node, i=0):
    source = node.getInput(i)
    return source.getScriptName() if source is not None else None


def node_rect(node):
    pos = node.getPosition()
    size = node.getSize()
    return QRectF(pos[0], pos[1], size[0], size[1])


def node_centre(node):
    return node_rect(node).center()


def frame_graph():
    QApplication.processEvents()
    QMetaObject.invokeMethod(root_graph(), "centerOnAllNodes")
    QApplication.processEvents()


def find_dialog(title):
    for w in QApplication.topLevelWidgets():
        try:
            if isinstance(w, QDialog) and w.isVisible() and w.windowTitle() == title:
                return w
        except RuntimeError:
            continue
    return None


_keepalive = []


def dialog_field(title):
    """The dialog's first line edit. A child wrapper dies with its parent's wrapper, so the dialog's
    wrapper is kept until the next lookup."""
    d = find_dialog(title)
    _keepalive[:] = [d]
    return d.findChildren(QLineEdit)[0] if d is not None else None


def dialog_press(title, button):
    d = find_dialog(title)
    d.findChildren(QDialogButtonBox)[0].button(button).click()
    QApplication.processEvents()


def close_dialog(title):
    """Cancels the dialog and waits until it is gone."""
    if find_dialog(title) is not None:
        dialog_press(title, QDialogButtonBox.Cancel)
    ok = yield ("until", lambda: find_dialog(title) is None, 5.0)
    require(ok, "the %r dialog closes" % title)


def create_anchor_on(node, name):
    """Create Anchor on node under the given name; returns the anchor."""
    select(node)
    yield from activate()
    QMetaObject.invokeMethod(root_graph(), "createAnchor")
    ok = yield ("until", lambda: find_dialog("Create Anchor") is not None, 5.0)
    require(ok, "the 'Create Anchor' dialog opens")
    dialog_field("Create Anchor").setText(name)
    QApplication.processEvents()
    dialog_press("Create Anchor", QDialogButtonBox.Ok)
    app = natron_app()
    ok = yield ("until", lambda: app.getNode(name) is not None and find_dialog("Create Anchor") is None, POLL_TIMEOUT_S)
    require(ok, "the anchor %s exists" % name)
    yield ("sleep", SETTLE_MS)
    return app.getNode(name)


def links_of(anchor_name):
    return [n for n in children(LINK_ID) if value(n, "anchorName") == anchor_name]


def anchor_menu():
    for w in QApplication.topLevelWidgets():
        try:
            if w.objectName() == ANCHOR_MENU and w.isVisible():
                return w
        except RuntimeError:
            continue
    return None


def close_anchor_menu():
    menu = anchor_menu()
    if menu is not None:
        press(Qt.Key_Escape, widget=menu.findChild(QLineEdit, ANCHOR_MENU_FILTER))
    ok = yield ("until", lambda: anchor_menu() is None, 5.0)
    require(ok, "the anchor menu closes")
