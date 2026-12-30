"""Shared steps for the ui-tour-* docs screenshot scenes: finding a colour knob's row in a node
panel, and sending keys and mouse presses the way the window system delivers them.

Events go to the main window through QApplication.sendEvent, as the Edit Mode GUI tests send
them: synthesized window-system events do not reach Natron's widgets under Xvfb.
"""
from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
from PySide6.QtGui import QKeyEvent, QMouseEvent
from PySide6.QtWidgets import QApplication, QWidget

import _docshot as ds

_held = []


def _children(root):
    out = []
    try:
        kids = root.findChildren(QWidget)
    except RuntimeError:
        return out
    for w in kids:
        try:
            w.objectName()
            out.append(w)
        except RuntimeError:
            continue
    return out


def _names_knob(w, name):
    try:
        return ("<b>%s</b>" % name) in (w.toolTip() or "")[:200]
    except RuntimeError:
        return False


def colour_knob_row(name):
    """The row widget of the colour knob with that script name in the one open panel: the row
    holding its colour selector button and a widget whose tooltip names the knob."""
    panel = ds.open_panel()
    if panel is None:
        return None
    _held.append(panel)
    for b in _children(panel):
        if b.objectName() != "ColorSelectorButton":
            continue
        row = b.parentWidget()
        if row is not None and any(_names_knob(w, name) for w in _children(row)):
            _held.extend((b, row))
            return row
    return None


def row_button(row, object_name):
    """The visible button of row with that object name, else any of that name."""
    found = [w for w in _children(row) if w.objectName() == object_name]
    for w in found:
        if w.isVisible():
            _held.append(w)
            return w
    if found:
        _held.append(found[0])
        return found[0]
    return None


def send_key(key, mods=Qt.NoModifier):
    win = ds.main_window()
    QApplication.sendEvent(win, QKeyEvent(QEvent.KeyPress, key, mods))
    QApplication.sendEvent(win, QKeyEvent(QEvent.KeyRelease, key, mods))
    QApplication.processEvents()


def _mouse(kind, global_point, button, buttons):
    win = ds.main_window()
    local = QPointF(win.mapFromGlobal(global_point))
    event = QMouseEvent(kind, local, QPointF(global_point), button, buttons, Qt.NoModifier)
    QApplication.sendEvent(win, event)
    QApplication.processEvents()


def press(global_point):
    _mouse(QEvent.MouseButtonPress, global_point, Qt.LeftButton, Qt.LeftButton)


def drag_to(global_point):
    _mouse(QEvent.MouseMove, global_point, Qt.NoButton, Qt.LeftButton)


def widget_centre(widget):
    return widget.mapToGlobal(QPoint(widget.width() // 2, widget.height() // 2))
