"""Helpers for the GUI scripts that read or drive the notification cards of the main window.

The cards, and the history's button bar, are direct children of the main window. Child wrappers die
with the wrapper of their parent, so every helper looks the widgets up again and reads what it needs
while it still holds the window; none returns a card."""
from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
from PySide6.QtGui import QEnterEvent, QKeyEvent, QWheelEvent
from PySide6.QtWidgets import (QAbstractButton, QApplication, QComboBox, QLabel, QLineEdit, QMainWindow, QToolButton,
                               QWidget)

import guitest as gt

TIMEOUT_S = 5.0
LABELS = ("notificationTitle", "notificationCount", "notificationTime", "notificationMessage")
WHEEL_STEP = 120


def main_window():
    for w in QApplication.topLevelWidgets():
        if isinstance(w, QMainWindow) and w.isVisible() and w.findChild(QToolButton, "notificationButton") is not None:
            return w
    return None


def unread_text():
    w = main_window()
    b = w.findChild(QToolButton, "notificationButton") if w is not None else None
    return b.text() if b is not None else None


def button_tooltip():
    w = main_window()
    b = w.findChild(QToolButton, "notificationButton") if w is not None else None
    return b.toolTip() if b is not None else ""


def press_bell():
    w = main_window()
    b = w.findChild(QToolButton, "notificationButton") if w is not None else None
    gt.require(b is not None, "found the notification button")
    b.click()


def set_timeouts(info_ms, warning_ms):
    """Overrides how long the toasts created from now on stay."""
    w = main_window()
    b = w.findChild(QToolButton, "notificationButton")
    b.setProperty("notificationInfoTimeoutMs", info_ms)
    b.setProperty("notificationWarningTimeoutMs", warning_ms)


def _visible_cards(window):
    found = [c for c in window.findChildren(QWidget, "notificationToast", Qt.FindDirectChildrenOnly) if c.isVisible()]
    found.sort(key=lambda c: c.y())
    return found


def _card_titled(window, title):
    for c in _visible_cards(window):
        label = c.findChild(QLabel, "notificationTitle")
        if label is not None and label.text() == title:
            return c
    return None


def cards():
    """The visible cards, top (oldest) to bottom (newest), as snapshots: the text of each of LABELS,
    "actions" (labels), "close" (whether there is a close button) and "rect" in window coordinates."""
    window = main_window()
    if window is None:
        return []
    snapshots = []
    for c in _visible_cards(window):
        snap = {"rect": c.geometry()}
        for name in LABELS:
            label = c.findChild(QLabel, name)
            snap[name] = label.text() if label is not None else None
        buttons = [b for b in c.findChildren(QAbstractButton, "notificationAction") if b.isVisible()]
        buttons.sort(key=lambda b: int(b.property("actionIndex")))
        snap["actions"] = [b.text() for b in buttons]
        close = c.findChild(QAbstractButton, "notificationToastClose")
        snap["close"] = close is not None and close.isVisible()
        snapshots.append(snap)
    return snapshots


def titles():
    return [c["notificationTitle"] for c in cards()]


def press_in_card(title, name, index=None):
    """Clicks the button called name on the card titled title, the action at index for an action button."""
    window = main_window()
    card = _card_titled(window, title) if window is not None else None
    if card is None:
        return False
    for b in card.findChildren(QAbstractButton, name):
        if b.isVisible() and (index is None or int(b.property("actionIndex")) == index):
            b.click()
            return True
    return False


def hover(title, inside):
    """Sends the card the event it gets when the mouse enters or leaves it."""
    window = main_window()
    card = _card_titled(window, title) if window is not None else None
    if card is None:
        return False
    if inside:
        local = QPointF(card.rect().center())
        event = QEnterEvent(local, local, QPointF(card.mapToGlobal(card.rect().center())))
    else:
        event = QEvent(QEvent.Leave)
    QApplication.sendEvent(card, event)
    return True


def wheel(title, steps):
    """Turns the wheel over the card by steps notches, towards older notifications when positive."""
    window = main_window()
    card = _card_titled(window, title) if window is not None else None
    if card is None:
        return False
    center = card.rect().center()
    event = QWheelEvent(QPointF(center), QPointF(card.mapToGlobal(center)), QPoint(0, 0),
                        QPoint(0, WHEEL_STEP * steps), Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False)
    QApplication.sendEvent(card, event)
    return True


def press_escape():
    window = main_window()
    QApplication.sendEvent(window, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))


def _visible_child(name):
    window = main_window()
    w = window.findChild(QWidget, name) if window is not None else None
    return w is not None and w.isVisible()


def history_shown():
    return _visible_child("notificationHistoryClear")


def empty_card_shown():
    return _visible_child("notificationHistoryEmpty")


def press_history_button(name):
    window = main_window()
    b = window.findChild(QAbstractButton, name) if window is not None else None
    if b is None or not b.isVisible():
        return False
    b.click()
    return True


def open_history():
    if not history_shown():
        press_bell()
    ok = yield ("until", history_shown, TIMEOUT_S)
    gt.require(ok, "the bell button shows the notification history")
    yield ("sleep", 300)


def close_history():
    if history_shown():
        press_bell()
    ok = yield ("until", lambda: not history_shown(), TIMEOUT_S)
    gt.require(ok, "the bell button hides the notification history")
    yield ("sleep", 200)


def clear_history():
    """Empties the history and hides it."""
    yield from open_history()
    gt.require(press_history_button("notificationHistoryClear"), "the notification history has a Clear All button")
    ok = yield ("until", lambda: not cards() and not unread_text(), TIMEOUT_S)
    gt.require(ok, "Clear All emptied the notifications (cards %r, button %r)" % (titles(), unread_text()))
    yield from close_history()


MESSAGE_LABELS = (("title", "messagesRowTitle"), ("message", "messagesRowMessage"),
                  ("count", "messagesRowCount"), ("time", "messagesRowTime"))


def _messages_panel(window):
    return window.findChild(QWidget, "messagesPanel") if window is not None else None


def messages_panel_shown():
    panel = _messages_panel(main_window())
    return panel is not None and panel.isVisible()


def messages_panel_rect():
    """The panel's rectangle in main window coordinates, None when it is not shown."""
    window = main_window()
    panel = _messages_panel(window)
    if panel is None or not panel.isVisible():
        return None
    rect = panel.rect()
    rect.moveTopLeft(panel.mapTo(window, rect.topLeft()))
    return rect


def message_rows():
    """The rows of the Messages panel in display order (newest first), as snapshots: the text of each
    label of MESSAGE_LABELS, "severity", "id" and "shown" (whether the filters let it through)."""
    panel = _messages_panel(main_window())
    container = panel.findChild(QWidget, "messagesList") if panel is not None else None
    if container is None:
        return []
    layout = container.layout()
    rows = []
    for i in range(layout.count()):
        row = layout.itemAt(i).widget()
        if row is None or row.objectName() != "messagesRow":
            continue
        snap = {"severity": row.property("severity"), "id": row.property("notificationId"), "shown": not row.isHidden()}
        for key, name in MESSAGE_LABELS:
            label = row.findChild(QLabel, name)
            snap[key] = label.text() if label is not None and not label.isHidden() else ""
        rows.append(snap)
    return rows


def message_titles():
    """Titles of the rows the filters let through, newest first."""
    return [r["title"] for r in message_rows() if r["shown"]]


def messages_empty_shown():
    panel = _messages_panel(main_window())
    label = panel.findChild(QLabel, "messagesEmpty") if panel is not None else None
    return label is not None and not label.isHidden()


def set_messages_severity(index):
    """0 lists everything, 1 warnings and errors, 2 errors only."""
    panel = _messages_panel(main_window())
    combo = panel.findChild(QComboBox, "messagesSeverityFilter") if panel is not None else None
    if combo is None:
        return False
    combo.setCurrentIndex(index)
    return True


def set_messages_text(text):
    panel = _messages_panel(main_window())
    edit = panel.findChild(QLineEdit, "messagesTextFilter") if panel is not None else None
    if edit is None:
        return False
    edit.setText(text)
    return True


def press_messages_button(name):
    panel = _messages_panel(main_window())
    b = panel.findChild(QAbstractButton, name) if panel is not None else None
    if b is None or not b.isVisible():
        return False
    b.click()
    return True
