"""A GUI test of the knob label gestures, on two Blurs, a Transform and a Grade.

Run with:
    docker exec natron-dev bash -c 'cd <tree> && \
        NATRON_GUI_TEST_OUT=build/m1036-shots GUI_TEST_TIMEOUT=600 \
        Tests/gui/run-gui-test.sh Tests/gui/m1036_knob_label_gestures.py <Natron binary or AppImage>'

Sections, with captioned screenshots (a NOTE "caption" line precedes each SHOT):
- select: a click on Blur size's label marks the label selected and fills it with the selection
  colour without changing the value, and Ctrl+E with the pointer on the node graph engages size.
- double-click: a double-click on the Transform's Rotate label engages rotate.
- move: with the mode on, a click on the Translate label moves the mode there with no undo step,
  a right-click on the Scale label opens its menu and leaves the mode on, and a click on the
  Grade's Gain label moves the mode to the other panel.
- copy: a plain drag of Blur size's label onto the other Blur's copies the value, and one undo
  restores it; a Shift drag copies the keys, and one undo removes them.
- bool: a drag from the Transform's Invert label leaves invert alone; a click still toggles it.

Labels get real events sent to them, which pass through Edit Mode's application event filter as
the window system's do. The drags are real: a press and a move on the label start the knob's own
drag, and a timer inside the drag's event loop delivers the drop and cancels the drag.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import guitest as gt
from guitest import check, report
import knob_edit_common as cm

from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, QRect, Qt, QTimer
from PySide6.QtGui import QContextMenuEvent, QCursor, QDrag, QGuiApplication, QKeyEvent, QMouseEvent
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QMainWindow

SETTLE_MS = 400
PANEL_MS = 900
TAP_MS = 20
# The X server delivers the move from QCursor.setPos() asynchronously; letting it land first
# keeps it from reaching Edit Mode in the middle of a later gesture.
POINTER_SETTLE_MS = 300


def main_window():
    for w in QApplication.topLevelWidgets():
        if isinstance(w, QMainWindow) and w.isVisible():
            return w
    return None


def node_graph_view():
    views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
    return views[0] if views else None


def first_named(name):
    for w in QApplication.allWidgets():
        try:
            if w.objectName() == name and w.isVisible():
                return w
        except RuntimeError:
            continue
    return None


def node(name):
    return cm.natron_app().getNode(name)


def create(plugin_id, x, y):
    import NatronEngine
    props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
    n = cm.natron_app().createNode(plugin_id, -1, None, props)
    gt.require(n is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
    n.setPosition(x, y)
    return n.getScriptName()


def open_panels(*names):
    """Leaves only the panels of names open, the last one on top."""
    import NatronGui
    gt.close_all_panels()
    view = node_graph_view()
    gui_app = NatronGui.natron.getGuiInstance(cm.natron_app().getAppID())
    for name in names:
        gui_app.selectNode(node(name), True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()
    ok = yield ("until", lambda: all(cm.panel_of(n) is not None and cm.panel_of(n).isVisible() for n in names), 10.0)
    gt.require(ok, "the panels of %s are open" % ", ".join(names))
    yield ("sleep", PANEL_MS)


def label(name, text):
    w = cm.label_widget(name, text)
    gt.require(w is not None, "%s shows a %s label" % (name, text))
    return w


def val(name, knob):
    p = node(name).getParam(knob)
    return tuple(round(p.getValue(d), 4) for d in range(p.getNumDimensions()))


def setv(name, knob, *values):
    p = node(name).getParam(knob)
    if p.getNumDimensions() == 1:
        p.setValue(values[0])
    else:
        p.set(*values)
    QApplication.processEvents()


def keys(name, knob, dimension=0):
    return node(name).getParam(knob).getNumKeys(dimension)


def screen_rect():
    return QGuiApplication.primaryScreen().geometry()


def shoot(w, name, caption, pad=40):
    """A cropped screenshot around w, announced by its caption."""
    if w is None or not w.isVisible():
        report("NOTE %s: nothing visible to shoot (%s)" % (name, caption))
        return
    QApplication.processEvents()
    r = QRect(w.mapToGlobal(QPoint(0, 0)), w.size())
    r = QRect(r.x() - pad, r.y() - pad, r.width() + 2 * pad, r.height() + 2 * pad).intersected(screen_rect())
    pix = QGuiApplication.primaryScreen().grabWindow(0, r.x(), r.y(), r.width(), r.height())
    path = os.path.join(gt.OUT, name + ".png")
    report("NOTE caption %s: %s" % (name, caption))
    report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)


def mouse(w, kind, button, buttons, pos=None, mods=Qt.NoModifier):
    p = QPointF(pos) if pos is not None else QPointF(w.width() / 2.0, w.height() / 2.0)
    QApplication.sendEvent(w, QMouseEvent(kind, p, QPointF(w.mapToGlobal(p)), button, buttons, mods))
    QApplication.processEvents()


def click(w, button=Qt.LeftButton):
    mouse(w, QEvent.MouseButtonPress, button, button)
    mouse(w, QEvent.MouseButtonRelease, button, Qt.NoButton)


def double_click(w):
    mouse(w, QEvent.MouseButtonPress, Qt.LeftButton, Qt.LeftButton)
    mouse(w, QEvent.MouseButtonRelease, Qt.LeftButton, Qt.NoButton)
    mouse(w, QEvent.MouseButtonDblClick, Qt.LeftButton, Qt.LeftButton)
    mouse(w, QEvent.MouseButtonRelease, Qt.LeftButton, Qt.NoButton)


def activate():
    win = main_window()
    win.activateWindow()
    QApplication.processEvents()
    return win


def put_pointer(g):
    QCursor.setPos(g)
    QApplication.processEvents()
    yield ("sleep", POINTER_SETTLE_MS)


def tap():
    QTest.keyPress(activate(), Qt.Key_E, Qt.ControlModifier)
    QApplication.processEvents()
    yield ("sleep", TAP_MS)
    QTest.keyRelease(main_window(), Qt.Key_E, Qt.ControlModifier)
    QApplication.processEvents()
    yield ("sleep", SETTLE_MS)


def engaged():
    return QApplication.overrideCursor() is not None


def leave():
    if engaged():
        target = main_window()
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, Qt.Key_Escape, Qt.NoModifier))
        QApplication.processEvents()
    yield ("sleep", SETTLE_MS)
    check(not engaged(), "Esc exits the mode")


def hud_knob():
    w = first_named("ColorTrackballHudBlock")
    return w.property("trackballHudKnob") if w is not None else None


def title_of(name, knob):
    return "%s: %s" % (name, knob)


def undo_action_text():
    a = cm.edit_menu_action("undo")
    return a.text() if a is not None else ""


def drag_label(source, text, modifiers, during):
    """Drags source's text label; during() runs inside the drag and must end it."""
    gt.require(cm.start_label_drag(source, text, modifiers, during), "dragged %s's %s label" % (source, text))


def drop_on_label(target, text, modifiers, result, shot=None):
    def during():
        if shot is not None:
            gt.shot(shot)
        w = cm.label_widget(target, text)
        if w is None:
            result.append(False)
        else:
            pos = QPoint(w.width() // 2, w.height() // 2)
            result.append(cm.send_drop(w, pos, cm.mime_of(cm.KNOB_LINK_MIME, b""), modifiers))
        QDrag.cancel()
    return during


def background_of(w):
    """The colour the widget paints in its top-left corner, clear of the label text."""
    QApplication.processEvents()
    return w.grab().toImage().pixelColor(2, 2)


def select_section(blur):
    gt.section("select")
    yield from open_panels(blur)
    size = label(blur, "Size")
    before = val(blur, "size")
    plain = background_of(size)
    click(size)
    yield ("sleep", SETTLE_MS)
    check(bool(size.property("editModeSelected")), "a click marks Blur size's label selected")
    highlighted = background_of(size)
    check(highlighted != plain and highlighted.lightness() > plain.lightness(),
          "and fills the label with the selection colour (%s, was %s)" % (highlighted.name(), plain.name()))
    check(val(blur, "size") == before, "and leaves size's value alone (%r)" % (val(blur, "size"),))
    check(not engaged(), "and does not engage the mode")
    shoot(size, "label-selected", "Blur size's label, selected by a click")
    yield from put_pointer(node_graph_view().mapToGlobal(node_graph_view().rect().center()))
    yield from tap()
    check(engaged() and hud_knob() == title_of(blur, "size"),
          "Ctrl+E with the pointer on the node graph engages the selected size (HUD title %r)" % hud_knob())
    yield from leave()


def double_click_section(transform):
    gt.section("double-click")
    yield from open_panels(transform)
    double_click(label(transform, "Rotate"))
    yield ("sleep", SETTLE_MS)
    check(engaged() and hud_knob() == title_of(transform, "rotate"),
          "a double-click on the Rotate label engages rotate (HUD title %r)" % hud_knob())
    yield from leave()


def move_section(transform, grade):
    gt.section("move")
    yield from open_panels(grade, transform)
    double_click(label(transform, "Rotate"))
    yield ("sleep", SETTLE_MS)
    gt.require(engaged(), "the mode is on")
    before = val(transform, "translate")
    undo_before = undo_action_text()
    click(label(transform, "Translate"))
    yield ("sleep", SETTLE_MS)
    check(engaged() and hud_knob() == title_of(transform, "translate"),
          "with the mode on, a click on the Translate label moves the mode there (HUD title %r)" % hud_knob())
    check(val(transform, "translate") == before, "and leaves translate's value alone")
    check(undo_action_text() == undo_before, "and adds no undo step (%r, was %r)" % (undo_action_text(), undo_before))

    scale = label(transform, "Scale")
    click(scale, Qt.RightButton)
    yield ("sleep", SETTLE_MS)
    check(engaged() and hud_knob() == title_of(transform, "translate"),
          "a right press and release on the Scale label leave the mode on translate (HUD title %r)" % hud_knob())
    seen = []

    def in_menu():
        popup = QApplication.activePopupWidget()
        seen.append(popup is not None)
        if popup is not None:
            shoot(popup, "label-menu-in-mode", "the Scale label's menu, opened with the mode on", pad=120)
            popup.close()

    QTimer.singleShot(300, in_menu)
    centre = QPoint(scale.width() // 2, scale.height() // 2)
    QApplication.sendEvent(scale, QContextMenuEvent(QContextMenuEvent.Mouse, centre, scale.mapToGlobal(centre)))
    QApplication.processEvents()
    yield ("until", lambda: bool(seen), 5.0)
    check(seen[:1] == [True], "a right-click on the Scale label opens its menu")
    yield ("sleep", SETTLE_MS)
    check(engaged() and hud_knob() == title_of(transform, "translate"),
          "closing the menu leaves the mode on translate (HUD title %r)" % hud_knob())

    click(label(grade, "Gain"))
    yield ("sleep", SETTLE_MS)
    check(engaged() and hud_knob() == "Gain",
          "a click on the Grade's Gain label moves the mode to the other panel (HUD title %r)" % hud_knob())
    yield from leave()


def copy_section(blur, other):
    gt.section("copy")
    setv(blur, "size", 12.0, 12.0)
    setv(other, "size", 3.0, 3.0)
    yield from open_panels(blur, other)
    result = []
    drag_label(blur, "Size", Qt.NoModifier, drop_on_label(other, "Size", Qt.NoModifier, result, "m1036_drag_value.png"))
    ok = yield ("until", lambda: val(other, "size") == (12.0, 12.0), 5.0)
    check(result[:1] == [True], "%s's Size label took the drop" % other)
    check(ok, "a plain drag copies size's value onto %s (%r)" % (other, val(other, "size")))
    check(keys(other, "size") == 0, "and sets no key on an unanimated target")
    check(val(blur, "size") == (12.0, 12.0), "and leaves %s's size alone" % blur)
    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: val(other, "size") == (3.0, 3.0), 5.0)
    check(ok, "one undo restores %s's size (%r)" % (other, val(other, "size")))

    gt.section("copy animation")
    source = node(blur).getParam("size")
    for d in range(2):
        source.setValueAtTime(1.0, 1, d)
        source.setValueAtTime(20.0, 10, d)
    QApplication.processEvents()
    result = []
    drag_label(blur, "Size", Qt.ShiftModifier, drop_on_label(other, "Size", Qt.ShiftModifier, result))
    ok = yield ("until", lambda: keys(other, "size", 0) == 2 and keys(other, "size", 1) == 2, 5.0)
    check(result[:1] == [True], "%s's Size label took the Shift drop" % other)
    check(ok, "a Shift drag copies size's two keys per component (%d, %d)" % (keys(other, "size", 0), keys(other, "size", 1)))
    target = node(other).getParam("size")
    check(abs(target.getValueAtTime(10, 0) - 20.0) < 1e-9, "the copied curve has the source's value at frame 10")
    gt.require(cm.undo(), "undo")
    ok = yield ("until", lambda: keys(other, "size", 0) == 0 and keys(other, "size", 1) == 0, 5.0)
    check(ok, "one undo removes the copied keys")
    check(val(other, "size") == (3.0, 3.0), "and gives %s's size back its value (%r)" % (other, val(other, "size")))


def bool_section(transform):
    gt.section("bool")
    yield from open_panels(transform)
    before = node(transform).getParam("invert").getValue()

    def cancel():
        QDrag.cancel()

    drag_label(transform, "Invert", Qt.NoModifier, cancel)
    yield ("sleep", SETTLE_MS)
    invert = label(transform, "Invert")
    mouse(invert, QEvent.MouseButtonRelease, Qt.LeftButton, Qt.NoButton,
          QPoint(invert.width() // 2 + QApplication.startDragDistance() * 4, invert.height() // 2))
    yield ("sleep", SETTLE_MS)
    check(node(transform).getParam("invert").getValue() == before, "a drag from the Invert label leaves invert alone")
    click(invert)
    yield ("sleep", SETTLE_MS)
    check(node(transform).getParam("invert").getValue() != before, "a click on the Invert label still toggles it")
    gt.require(cm.undo(), "undo")
    yield ("sleep", SETTLE_MS)
    check(node(transform).getParam("invert").getValue() == before, "and one undo toggles it back")


def steps():
    yield from cm.wait_for_graph()
    win = main_window()
    yield ("until", lambda: win.isActiveWindow(), 10.0)
    import NatronEngine
    settings = NatronEngine.natron.getSettings()
    settings.getParam("editModeFeedback").set(0)
    settings.getParam("editModeHintDisplay").set(0)
    blur = create("Blur", 0, 0)
    other = create("Blur", 200, 0)
    transform = create("Transform", 400, 0)
    grade = create("Grade", 600, 0)
    setv(blur, "size", 12.0, 12.0)

    yield from select_section(blur)
    yield from double_click_section(transform)
    yield from move_section(transform, grade)
    yield from copy_section(blur, other)
    yield from bool_section(transform)
    check(not engaged(), "the run ends with the mode off")


cm.start(steps(), watchdog_s=500)
