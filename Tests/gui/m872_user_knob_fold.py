"""A GUI test that multi-dimension value knobs show the fold button whether or not they have a
slider. A Float added from the knob editor's palette gets a 0 to 1 display range, and made 3D it
shows a slider and the fold button; a 2D Double made from Python, with no display range, shows the
fold button and no slider. Folding the 2D one and typing 4 in its single field sets both
dimensions to 4; unfolding it shows both fields again, and it has no rows button. The 3D Float goes
through its three layouts: folded (one field and a slider), unfolded (three fields on one row) and
in rows (one row per dimension, each with a field and a slider), where typing in row y changes y
alone; a rebuilt panel keeps the rows. Driven by Tests/gui/run-gui-test.sh.

Screenshots: m872-transform-panel.png, a Transform's settings panel; m872-fold-folded.png,
m872-fold-unfolded.png and m872-fold-down.png, Blur's User page with the 3D Float folded, unfolded
and in rows.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m872-user-knob-fold/out GUI_TEST_TIMEOUT=240 \\
        Tests/gui/run-gui-test.sh Tests/gui/m872_user_knob_fold.py <AppImage or build/fast/App/Natron>'
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import guitest as gt
from guitest import check
import knob_edit_common as cm

from PySide6.QtCore import QEvent, QPoint, Qt
from PySide6.QtGui import QKeyEvent
from PySide6.QtWidgets import QAbstractButton, QApplication, QLineEdit, QWidget

FOLD_TOOLTIP = "Switch between a single value for all dimensions and multiple values."
ROWS_TOOLTIP = "Show each dimension on a row of its own, with its own slider."
PLAIN = "m872Plain"


def knob_boxes(name, knob):
    """The visible spin boxes of that knob of node name, top to bottom then left to right, found by
    the knob's script name in their tooltip."""
    p = cm.panel_of(name)
    if p is None:
        return []
    tag = "<b>%s</b>" % knob
    boxes = []
    for w in p.findChildren(QLineEdit):
        try:
            if gt.class_name(w) == "SpinBox" and w.isVisible() and tag in w.toolTip():
                boxes.append(w)
        except RuntimeError:
            continue
    boxes.sort(key=lambda w: (w.mapTo(p, QPoint(0, 0)).y(), w.mapTo(p, QPoint(0, 0)).x()))
    return boxes


def row_of(name, knob):
    """The widget holding the knob's fields, slider and fold button: the parent of the field's box."""
    boxes = knob_boxes(name, knob)
    if not boxes:
        return None
    box = boxes[0].parentWidget()
    return box.parentWidget() if box is not None else None


_row_wrappers = {}


def button_with_tooltip(name, knob, tooltip):
    row = row_of(name, knob)
    if row is None:
        return None
    # A child's wrapper dies with its parent's, so the returned button needs the row's kept.
    _row_wrappers[(name, knob)] = row
    for b in row.findChildren(QAbstractButton):
        try:
            if b.isVisible() and tooltip in cm.plain_text(b.toolTip()):
                return b
        except RuntimeError:
            continue
    return None


def fold_button(name, knob):
    return button_with_tooltip(name, knob, FOLD_TOOLTIP)


def rows_button(name, knob):
    return button_with_tooltip(name, knob, ROWS_TOOLTIP)


def sliders_shown(name, knob):
    """How many of the knob's sliders show: the row's, and one per row of dimensions below it.
    A slider is the knob's when the widget holding it also holds one of the knob's fields."""
    row = row_of(name, knob)
    if row is None:
        return 0
    column = row.parentWidget() or row
    _row_wrappers[(name, knob, "column")] = column
    tag = "<b>%s</b>" % knob
    count = 0
    for w in column.findChildren(QWidget):
        try:
            if gt.class_name(w) != "ScaleSliderQWidget" or not w.isVisible():
                continue
            holder = w.parentWidget()
            if holder is not None and any(tag in b.toolTip() for b in holder.findChildren(QLineEdit)):
                count += 1
        except RuntimeError:
            continue
    return count


def slider_shown(name, knob):
    return sliders_shown(name, knob) > 0


def set_folded(name, knob, folded):
    """Clicks the knob's fold button when it is not already in that state; returns whether the
    button was there."""
    b = fold_button(name, knob)
    if b is None:
        return False
    if b.isChecked() == folded:
        b.click()
        QApplication.processEvents()
    return True


def is_folded(name, knob):
    b = fold_button(name, knob)
    return b is not None and not b.isChecked()


def set_in_rows(name, knob, in_rows):
    """Clicks the knob's rows button when it is not already in that state; returns whether the
    button was there."""
    b = rows_button(name, knob)
    if b is None:
        return False
    if b.isChecked() != in_rows:
        b.click()
        QApplication.processEvents()
    return True


def is_in_rows(name, knob):
    b = rows_button(name, knob)
    return b is not None and b.isChecked()


def distinct_rows(name, knob):
    return len(set(w.mapTo(cm.panel_of(name), QPoint(0, 0)).y() for w in knob_boxes(name, knob)))


def type_into(name, knob, index, text):
    boxes = knob_boxes(name, knob)
    if not check(len(boxes) > index, "%s.%s shows field %d" % (name, knob, index)):
        return False
    box = boxes[index]
    box.setFocus()
    box.setText(text)
    QApplication.sendEvent(box, QKeyEvent(QEvent.KeyPress, Qt.Key_Return, Qt.NoModifier))
    QApplication.sendEvent(box, QKeyEvent(QEvent.KeyRelease, Qt.Key_Return, Qt.NoModifier))
    QApplication.processEvents()
    return True


def type_into_first(name, knob, text):
    return type_into(name, knob, 0, text)


def steps():
    yield from cm.wait_for_graph()

    gt.section("transform panel")
    yield from cm.open_blur(-400, 0, editing=False, plugin_id="Transform")
    yield ("sleep", 800)
    gt.shot("m872-transform-panel.png")
    gt.close_all_panels()
    yield ("sleep", 300)

    gt.section("user knobs")
    name = yield from cm.open_blur(0, 0)
    gt.require(cm.add(name, "Float"), "added a Float from the palette of %s" % name)
    ok = yield ("until", lambda: bool(cm.selected(name)), 5.0)
    gt.require(ok, "the new Float is selected")
    float_name = str(cm.selected(name))
    node = cm.natron_app().getNode(name)
    param = node.getParam(float_name)
    gt.require(param is not None, "%s has the new Float %s" % (name, float_name))
    check(param.getDisplayMinimum(0) == 0.0 and param.getDisplayMaximum(0) == 1.0,
          "the new Float has a 0 to 1 display range (%r, %r)" % (param.getDisplayMinimum(0), param.getDisplayMaximum(0)))
    widened = node.changeParamType(param, "Double3D")
    gt.require(widened is not None, "made %s 3D" % float_name)
    for i in range(3):
        check(widened.getDisplayMinimum(i) == 0.0 and widened.getDisplayMaximum(i) == 1.0,
              "the 3D Float's dimension %d keeps the 0 to 1 display range (%r, %r)"
              % (i, widened.getDisplayMinimum(i), widened.getDisplayMaximum(i)))

    plain = node.createDouble2DParam(PLAIN, "Plain")
    gt.require(plain is not None, "created the 2D Double %s" % PLAIN)
    node.refreshUserParamsGUI()
    gt.require(cm.set_editing(name, False), "left edit mode on %s" % name)
    ok = yield ("until", lambda: not cm.is_editing(name), 5.0)
    gt.require(ok, "%s's panel left edit mode" % name)
    gt.require(cm.show_page(name, "userNatron"), "showed the User page of %s" % name)
    ok = yield ("until", lambda: fold_button(name, float_name) is not None and fold_button(name, PLAIN) is not None, 10.0)
    check(fold_button(name, float_name) is not None, "the 3D user Float shows the fold button")
    gt.require(fold_button(name, PLAIN) is not None, "the 2D Double without a display range shows the fold button")
    yield ("sleep", 300)

    gt.section("fold without a slider")
    gt.require(set_folded(name, PLAIN, True), "clicked the fold button of %s" % PLAIN)
    ok = yield ("until", lambda: is_folded(name, PLAIN) and len(knob_boxes(name, PLAIN)) == 1, 5.0)
    check(ok, "folded, %s shows one field (got %d)" % (PLAIN, len(knob_boxes(name, PLAIN))))
    check(not slider_shown(name, PLAIN), "folded, %s shows no slider" % PLAIN)
    if type_into_first(name, PLAIN, "4"):
        ok = yield ("until", lambda: plain.getValue(0) == 4.0 and plain.getValue(1) == 4.0, 5.0)
        check(ok, "typing 4 in the folded field sets both dimensions (%r, %r)" % (plain.getValue(0), plain.getValue(1)))
    gt.require(set_folded(name, PLAIN, False), "clicked the fold button of %s again" % PLAIN)
    ok = yield ("until", lambda: not is_folded(name, PLAIN) and len(knob_boxes(name, PLAIN)) == 2, 5.0)
    check(ok, "unfolded, %s shows both fields (got %d)" % (PLAIN, len(knob_boxes(name, PLAIN))))
    check(not slider_shown(name, PLAIN), "unfolded, %s shows no slider" % PLAIN)
    check(rows_button(name, PLAIN) is None, "%s, with no slider, has no rows button" % PLAIN)

    gt.section("fold with a slider")
    gt.require(set_folded(name, float_name, True), "clicked the fold button of %s" % float_name)
    ok = yield ("until", lambda: is_folded(name, float_name) and len(knob_boxes(name, float_name)) == 1, 5.0)
    check(ok, "folded, %s shows one field (got %d)" % (float_name, len(knob_boxes(name, float_name))))
    check(sliders_shown(name, float_name) == 1, "folded, %s shows one slider (got %d)" % (float_name, sliders_shown(name, float_name)))
    gt.require(rows_button(name, float_name) is not None, "%s has a rows button" % float_name)
    check(not is_in_rows(name, float_name), "folded, the rows button of %s is up" % float_name)
    yield ("sleep", 300)
    gt.shot("m872-fold-folded.png")

    gt.section("unfolded on one row")
    gt.require(set_folded(name, float_name, False), "clicked the fold button of %s again" % float_name)
    ok = yield ("until", lambda: not is_folded(name, float_name) and len(knob_boxes(name, float_name)) == 3, 5.0)
    check(ok, "unfolded, %s shows its three fields (got %d)" % (float_name, len(knob_boxes(name, float_name))))
    check(distinct_rows(name, float_name) == 1, "unfolded, the three fields of %s share one row" % float_name)
    check(sliders_shown(name, float_name) == 0, "unfolded, %s shows no slider (got %d)" % (float_name, sliders_shown(name, float_name)))
    check(not is_in_rows(name, float_name), "unfolded, the rows button of %s is up" % float_name)
    yield ("sleep", 300)
    gt.shot("m872-fold-unfolded.png")

    gt.section("in rows")
    gt.require(set_in_rows(name, float_name, True), "clicked the rows button of %s" % float_name)
    ok = yield ("until", lambda: is_in_rows(name, float_name) and sliders_shown(name, float_name) == 3, 5.0)
    check(ok, "in rows, %s shows three sliders (got %d)" % (float_name, sliders_shown(name, float_name)))
    check(len(knob_boxes(name, float_name)) == 3, "in rows, %s shows three fields (got %d)" % (float_name, len(knob_boxes(name, float_name))))
    check(distinct_rows(name, float_name) == 3, "in rows, each field of %s has a row of its own (got %d rows)" % (float_name, distinct_rows(name, float_name)))
    check(not is_folded(name, float_name), "in rows, %s stays unfolded" % float_name)
    before = [widened.getValue(i) for i in range(3)]
    if type_into(name, float_name, 1, "0.625"):
        ok = yield ("until", lambda: widened.getValue(1) == 0.625, 5.0)
        check(ok, "typing in row y sets y (%r)" % widened.getValue(1))
        check(widened.getValue(0) == before[0] and widened.getValue(2) == before[2],
              "typing in row y leaves x and z alone (%r, %r; were %r, %r)" % (widened.getValue(0), widened.getValue(2), before[0], before[2]))
    yield ("sleep", 300)
    gt.shot("m872-fold-down.png")

    gt.section("rows survive a rebuilt panel")
    node.refreshUserParamsGUI()
    QApplication.processEvents()
    cm.show_page(name, "userNatron")
    ok = yield ("until", lambda: is_in_rows(name, float_name) and sliders_shown(name, float_name) == 3, 10.0)
    check(ok, "after a rebuild, %s is still in rows (%d sliders)" % (float_name, sliders_shown(name, float_name)))

    gt.section("back to one row and folded")
    gt.require(set_in_rows(name, float_name, False), "clicked the rows button of %s again" % float_name)
    ok = yield ("until", lambda: not is_in_rows(name, float_name) and distinct_rows(name, float_name) == 1, 5.0)
    check(ok, "out of rows, the fields of %s share one row again" % float_name)
    check(len(knob_boxes(name, float_name)) == 3 and sliders_shown(name, float_name) == 0,
          "out of rows, %s shows three fields and no slider (%d, %d)" % (float_name, len(knob_boxes(name, float_name)), sliders_shown(name, float_name)))
    gt.require(set_in_rows(name, float_name, True), "clicked the rows button of %s once more" % float_name)
    ok = yield ("until", lambda: sliders_shown(name, float_name) == 3, 5.0)
    check(ok, "back in rows, %s shows three sliders" % float_name)
    gt.finish()


cm.start(steps())
