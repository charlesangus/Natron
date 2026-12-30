import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

import guitest as gt
from guitest import check
import knob_edit_common as cm

from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
from PySide6.QtGui import QKeyEvent, QMouseEvent
from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QVBoxLayout, QWidget

FOLD_TOOLTIP = "Switch between a single value for all dimensions and multiple values."
ROWS_TOOLTIP = "Show each dimension on a row of its own, with its own slider."
PLAIN = "m872Plain"
COLOR = "m872Color"
COLOR_A = "m872ColorA"
# A button's right edge may sit this far left of the row's: the page's own spacing.
FLUSH_SLACK = 6
# Room between two neighbouring widgets on one line: the line's spacing and the knob's own.
ADJACENT_SLACK = 4


def knob_boxes(name, knob):
    # A spin box names its knob only in its tooltip.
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


def shown_sliders(name, knob):
    # Sliders carry no knob name, so one belongs to the knob when its holder also holds a field.
    row = row_of(name, knob)
    if row is None:
        return []
    column = row.parentWidget() or row
    _row_wrappers[(name, knob, "column")] = column
    tag = "<b>%s</b>" % knob
    found = []
    for w in column.findChildren(QWidget):
        try:
            if gt.class_name(w) != "ScaleSliderQWidget" or not w.isVisible():
                continue
            holder = w.parentWidget()
            if holder is not None and any(tag in b.toolTip() for b in holder.findChildren(QLineEdit)):
                found.append(w)
        except RuntimeError:
            continue
    found.sort(key=lambda w: w.mapTo(column, QPoint(0, 0)).y())
    return found


def sliders_shown(name, knob):
    return len(shown_sliders(name, knob))


def press_slider(slider, x):
    pos = QPointF(x, slider.height() / 2.0)
    for etype, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
        QApplication.sendEvent(slider, QMouseEvent(etype, pos, slider.mapToGlobal(pos), Qt.LeftButton, buttons, Qt.NoModifier))
    QApplication.processEvents()


def slider_ends(slider, read):
    # A press past either end of the track clamps to that end of the slider's range, which the
    # knob then holds.
    press_slider(slider, 1)
    low = read()
    press_slider(slider, slider.width() - 2)
    high = read()
    return low, high


def close_to(a, b):
    return abs(a - b) <= 1e-6 * max(1.0, abs(b))


def check_row_sliders(name, knob, param, n_dims, expected):
    sliders = shown_sliders(name, knob)
    if not check(len(sliders) == n_dims, "in rows, %s shows a slider per dimension (%d of %d)" % (knob, len(sliders), n_dims)):
        return
    saved = [param.getValue(i) for i in range(n_dims)]
    for i, slider in enumerate(sliders):
        low, high = slider_ends(slider, lambda i=i: param.getValue(i))
        check(close_to(low, expected[0]) and close_to(high, expected[1]),
              "the row slider of %s dimension %d runs %r to %r (got %r to %r)" % (knob, i, expected[0], expected[1], low, high))
    for i, v in enumerate(saved):
        param.setValue(v, i)
    QApplication.processEvents()


def flush_right_gap(name, knob):
    # How far the fold button's right edge sits left of the end of the knob's row: the row's own
    # end, then the room to the next widget on the line or to the line's end.
    b = fold_button(name, knob)
    if b is None:
        return None
    row = b.parentWidget()
    gap = row.width() - (b.x() + b.width())
    column = row
    line = row.parentWidget()
    if line is not None and isinstance(line.layout(), QVBoxLayout):
        column = line
        line = line.parentWidget()
    if line is None:
        return gap
    _row_wrappers[(name, knob, "line")] = line
    limit = line.width()
    margins = line.layout().contentsMargins() if line.layout() is not None else None
    if margins is not None:
        limit -= margins.right()
    for w in line.children():
        if isinstance(w, QWidget) and w is not column and not w.isWindow() and w.isVisible() and w.x() > column.x():
            limit = min(limit, w.x())
    return gap + (limit - (column.x() + column.width()))


def check_flush_right(name, knob):
    gap = flush_right_gap(name, knob)
    check(gap is not None and 0 <= gap <= FLUSH_SLACK,
          "the fold button of %s sits at the right end of its row (%r px short)" % (knob, gap))


def right_in_panel(name, w):
    p = cm.panel_of(name)
    return w.mapTo(p, QPoint(w.width(), 0)).x()


def left_in_panel(name, w):
    return w.mapTo(cm.panel_of(name), QPoint(0, 0)).x()


def color_row_child(name, knob, cls, object_name=None):
    # The swatch and the adjust toggle sit in the colour knob's own row, beside its fields.
    row = row_of(name, knob)
    if row is None:
        return None
    _row_wrappers[(name, knob)] = row
    for w in row.findChildren(cls):
        try:
            if not w.isVisible():
                continue
            if object_name is not None and w.objectName() != object_name:
                continue
            if object_name is None and gt.class_name(w) != "ColorPickerLabel":
                continue
            return w
        except RuntimeError:
            continue
    return None


def project_width(node_name):
    node = cm.natron_app().getNode(node_name)
    if node is None:
        return None
    rect = node.getOutputFormat(1, 0)
    return float(rect.x2 - rect.x1)


def button_with_text(name, text):
    p = cm.panel_of(name)
    if p is None:
        return None
    for b in p.findChildren(QAbstractButton):
        try:
            if b.isVisible() and b.text() == text:
                return b
        except RuntimeError:
            continue
    return None


def check_line_ends_with(name, knob, trailing):
    # The knob's column and the trailing button share one line widget; the button ends the line
    # and the knob's fold button ends right against it.
    fold = fold_button(name, knob)
    if not check(fold is not None and trailing is not None, "%s and the button after it on its line show" % knob):
        return
    line = trailing.parentWidget()
    _row_wrappers[(name, knob, "trailing line")] = line
    trailing_right = trailing.x() + trailing.width()
    others = [w for w in line.children()
              if isinstance(w, QWidget) and w is not trailing and not w.isWindow() and w.isVisible()]
    check(all(w.x() + w.width() <= trailing.x() for w in others),
          "%s is the rightmost widget on the line of %s" % (trailing.text(), knob))
    limit = line.width()
    if line.layout() is not None:
        limit -= line.layout().contentsMargins().right()
    check(0 <= limit - trailing_right <= FLUSH_SLACK,
          "%s sits at the right end of its line (%d px short)" % (trailing.text(), limit - trailing_right))
    gap = left_in_panel(name, trailing) - right_in_panel(name, fold)
    check(0 <= gap <= ADJACENT_SLACK,
          "the fold button of %s ends right against %s (%d px apart)" % (knob, trailing.text(), gap))
    rows = rows_button(name, knob)
    if rows is not None:
        check(rows.x() < fold.x() and right_in_panel(name, rows) <= left_in_panel(name, fold),
              "the rows button of %s sits just left of its fold button" % knob)


def slider_shown(name, knob):
    return sliders_shown(name, knob) > 0


def set_folded(name, knob, folded):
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
    transform = yield from cm.open_blur(-400, 0, editing=False, plugin_id="Transform")
    yield ("sleep", 800)
    gt.shot("m872-transform-panel.png")
    translate = cm.natron_app().getNode(transform).getParam("translate")
    gt.require(translate is not None, "%s has a translate" % transform)
    ok = yield ("until", lambda: fold_button(transform, "translate") is not None, 10.0)
    gt.require(ok, "the translate of %s shows the fold button" % transform)
    check_flush_right(transform, "translate")
    gt.require(rows_button(transform, "translate") is not None, "the translate of %s, with no slider of its own, has a rows button" % transform)
    check(not slider_shown(transform, "translate"), "on one row, the translate of %s shows no slider" % transform)
    gt.require(set_in_rows(transform, "translate", True), "clicked the rows button of the translate of %s" % transform)
    ok = yield ("until", lambda: is_in_rows(transform, "translate") and sliders_shown(transform, "translate") == 2, 5.0)
    check(ok, "in rows, the translate of %s shows two sliders (got %d)" % (transform, sliders_shown(transform, "translate")))
    check(distinct_rows(transform, "translate") == 2, "in rows, each field of the translate of %s has a row of its own" % transform)
    yield ("sleep", 300)
    gt.shot("m872-transform-translate-rows.png")
    width = project_width(transform)
    gt.require(width is not None and width > 0, "read the project format's width (%r)" % width)
    check_row_sliders(transform, "translate", translate, 2, (-width, width))
    check_flush_right(transform, "translate")
    gt.require(set_in_rows(transform, "translate", False), "clicked the rows button of the translate of %s again" % transform)
    ok = yield ("until", lambda: not is_in_rows(transform, "translate") and sliders_shown(transform, "translate") == 0, 5.0)
    check(ok, "out of rows, the translate of %s shows no slider again" % transform)

    gt.section("center shares its line with reset center")
    ok = yield ("until", lambda: fold_button(transform, "center") is not None and button_with_text(transform, "Reset Center") is not None, 5.0)
    gt.require(ok, "the center of %s shows its fold button and Reset Center" % transform)
    gt.shot("m872-transform-center.png")
    check_line_ends_with(transform, "center", button_with_text(transform, "Reset Center"))
    center = cm.natron_app().getNode(transform).getParam("center")
    gt.require(center is not None, "%s has a center" % transform)
    gt.require(set_in_rows(transform, "center", True), "clicked the rows button of the center of %s" % transform)
    ok = yield ("until", lambda: is_in_rows(transform, "center") and sliders_shown(transform, "center") == 2, 5.0)
    check(ok, "in rows, the center of %s shows two sliders (got %d)" % (transform, sliders_shown(transform, "center")))
    check_row_sliders(transform, "center", center, 2, (-width, width))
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
    color = node.createColorParam(COLOR, "Tint", False)
    gt.require(color is not None, "created the RGB Color %s" % COLOR)
    color_a = node.createColorParam(COLOR_A, "Tint Alpha", True)
    gt.require(color_a is not None, "created the RGBA Color %s" % COLOR_A)
    node.refreshUserParamsGUI()
    gt.require(cm.set_editing(name, False), "left edit mode on %s" % name)
    ok = yield ("until", lambda: not cm.is_editing(name), 5.0)
    gt.require(ok, "%s's panel left edit mode" % name)
    gt.require(cm.show_page(name, "userNatron"), "showed the User page of %s" % name)
    ok = yield ("until", lambda: all(fold_button(name, k) is not None for k in (float_name, PLAIN, COLOR, COLOR_A)), 10.0)
    check(fold_button(name, float_name) is not None, "the 3D user Float shows the fold button")
    gt.require(fold_button(name, PLAIN) is not None, "the 2D Double without a display range shows the fold button")
    gt.require(fold_button(name, COLOR) is not None, "the Color shows the fold button")
    yield ("sleep", 300)

    gt.section("flush right")
    for knob in (float_name, PLAIN, COLOR):
        check_flush_right(name, knob)
    plain_fold = fold_button(name, PLAIN)
    color_fold = fold_button(name, COLOR)
    if check(plain_fold is not None and color_fold is not None, "%s and %s both show their fold buttons" % (PLAIN, COLOR)):
        check(right_in_panel(name, color_fold) == right_in_panel(name, plain_fold),
              "the Color's fold button ends where the 2D Double's does (%d, %d)"
              % (right_in_panel(name, color_fold), right_in_panel(name, plain_fold)))
        check(color_fold.size() == plain_fold.size(), "the Color's fold button is the 2D Double's size (%r, %r)"
              % (color_fold.size(), plain_fold.size()))

    gt.section("color buttons match the rows button")
    color_rows = rows_button(name, COLOR)
    adjust = color_row_child(name, COLOR, QAbstractButton, "ColorSelectorButton")
    swatch = color_row_child(name, COLOR, QLabel)
    if check(color_rows is not None and adjust is not None and swatch is not None,
             "the Color shows its rows button, adjust toggle and swatch"):
        check(adjust.height() == color_rows.height() and adjust.width() == color_rows.width(),
              "the adjust toggle is the rows button's size (%r, %r)" % (adjust.size(), color_rows.size()))
        check(gt.class_name(adjust) == gt.class_name(color_rows),
              "the adjust toggle is drawn as the rows button is (%s, %s)" % (gt.class_name(adjust), gt.class_name(color_rows)))
        check(swatch.height() == color_rows.height(),
              "the swatch is the rows button's height (%d, %d)" % (swatch.height(), color_rows.height()))

    gt.section("fold without a display range")
    gt.require(set_folded(name, PLAIN, True), "clicked the fold button of %s" % PLAIN)
    ok = yield ("until", lambda: is_folded(name, PLAIN) and len(knob_boxes(name, PLAIN)) == 1, 5.0)
    check(ok, "folded, %s shows one field (got %d)" % (PLAIN, len(knob_boxes(name, PLAIN))))
    check(sliders_shown(name, PLAIN) == 1, "folded, %s shows the slider of its fallback range" % PLAIN)
    if type_into_first(name, PLAIN, "4"):
        ok = yield ("until", lambda: plain.getValue(0) == 4.0 and plain.getValue(1) == 4.0, 5.0)
        check(ok, "typing 4, past the slider's range, in the folded field sets both dimensions (%r, %r)" % (plain.getValue(0), plain.getValue(1)))
    gt.require(set_folded(name, PLAIN, False), "clicked the fold button of %s again" % PLAIN)
    ok = yield ("until", lambda: not is_folded(name, PLAIN) and len(knob_boxes(name, PLAIN)) == 2, 5.0)
    check(ok, "unfolded, %s shows both fields (got %d)" % (PLAIN, len(knob_boxes(name, PLAIN))))
    check(not slider_shown(name, PLAIN), "unfolded on one row, %s shows no slider" % PLAIN)
    gt.require(set_in_rows(name, PLAIN, True), "clicked the rows button of %s" % PLAIN)
    ok = yield ("until", lambda: is_in_rows(name, PLAIN) and sliders_shown(name, PLAIN) == 2, 5.0)
    check(ok, "in rows, %s shows two sliders (got %d)" % (PLAIN, sliders_shown(name, PLAIN)))
    check_row_sliders(name, PLAIN, plain, 2, (0.0, 1.0))
    check_flush_right(name, PLAIN)
    gt.require(set_in_rows(name, PLAIN, False), "clicked the rows button of %s again" % PLAIN)
    ok = yield ("until", lambda: not is_in_rows(name, PLAIN) and distinct_rows(name, PLAIN) == 1, 5.0)
    check(ok, "out of rows, the fields of %s share one row again" % PLAIN)

    gt.section("rgba color buttons match the rows button")
    plain_fold = fold_button(name, PLAIN)
    plain_rows = rows_button(name, PLAIN)
    rgba_fold = fold_button(name, COLOR_A)
    rgba_rows = rows_button(name, COLOR_A)
    if check(plain_fold is not None and rgba_fold is not None, "%s shows its fold button" % COLOR_A):
        check(right_in_panel(name, rgba_fold) == right_in_panel(name, plain_fold),
              "the RGBA Color's fold button ends where the 2D Double's does (%d, %d)"
              % (right_in_panel(name, rgba_fold), right_in_panel(name, plain_fold)))
        check(rgba_fold.size() == plain_fold.size(), "the RGBA Color's fold button is the 2D Double's size (%r, %r)"
              % (rgba_fold.size(), plain_fold.size()))
    rgba_adjust = color_row_child(name, COLOR_A, QAbstractButton, "ColorSelectorButton")
    rgba_swatch = color_row_child(name, COLOR_A, QLabel)
    if check(rgba_rows is not None and rgba_adjust is not None and rgba_swatch is not None,
             "the RGBA Color shows its rows button, adjust toggle and swatch"):
        check(rgba_adjust.size() == rgba_rows.size(),
              "the RGBA adjust toggle is the rows button's size (%r, %r)" % (rgba_adjust.size(), rgba_rows.size()))
        check(gt.class_name(rgba_adjust) == gt.class_name(rgba_rows),
              "the RGBA adjust toggle is drawn as the rows button is (%s, %s)"
              % (gt.class_name(rgba_adjust), gt.class_name(rgba_rows)))
        check(rgba_swatch.height() == rgba_rows.height(),
              "the RGBA swatch is the rows button's height (%d, %d)" % (rgba_swatch.height(), rgba_rows.height()))

    gt.section("color rows")
    gt.require(rows_button(name, COLOR) is not None, "the Color has the same rows button as the other knobs")
    fold = fold_button(name, COLOR)
    rows = rows_button(name, COLOR)
    check(rows is not None and fold is not None and rows.parentWidget() is fold.parentWidget() and rows.x() < fold.x(),
          "the Color's rows button sits just left of its fold button")
    gt.require(set_in_rows(name, COLOR, True), "clicked the rows button of %s" % COLOR)
    ok = yield ("until", lambda: is_in_rows(name, COLOR) and sliders_shown(name, COLOR) == 3, 5.0)
    check(ok, "in rows, %s shows a slider per channel (got %d)" % (COLOR, sliders_shown(name, COLOR)))
    check(distinct_rows(name, COLOR) == 3, "in rows, each channel of %s has a row of its own" % COLOR)
    yield ("sleep", 300)
    gt.shot("m872-color-rows.png")
    check_row_sliders(name, COLOR, color, 3, (0.0, 1.0))
    check_flush_right(name, COLOR)
    gt.require(set_in_rows(name, COLOR_A, True), "clicked the rows button of %s" % COLOR_A)
    ok = yield ("until", lambda: is_in_rows(name, COLOR_A) and sliders_shown(name, COLOR_A) == 4, 5.0)
    check(ok, "in rows, %s shows a slider per channel (got %d)" % (COLOR_A, sliders_shown(name, COLOR_A)))
    check(distinct_rows(name, COLOR_A) == 4, "in rows, each channel of %s has a row of its own" % COLOR_A)
    check_row_sliders(name, COLOR_A, color_a, 4, (0.0, 1.0))
    check_flush_right(name, COLOR_A)
    yield ("sleep", 300)
    gt.shot("m872-color-rows-rgba.png")
    gt.require(set_folded(name, COLOR, True), "folded %s" % COLOR)
    ok = yield ("until", lambda: is_folded(name, COLOR) and not is_in_rows(name, COLOR), 5.0)
    check(ok, "folding %s takes it out of rows" % COLOR)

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

    gt.section("hidden and shown again on one row")
    widened.setVisible(False)
    ok = yield ("until", lambda: len(knob_boxes(name, float_name)) == 0, 5.0)
    check(ok, "hidden, %s shows no field" % float_name)
    widened.setVisible(True)
    ok = yield ("until", lambda: len(knob_boxes(name, float_name)) == 3, 5.0)
    check(ok, "shown again, %s shows its three fields (got %d)" % (float_name, len(knob_boxes(name, float_name))))
    check(distinct_rows(name, float_name) == 1 and sliders_shown(name, float_name) == 0,
          "shown again, %s stays on one row with no slider (%d rows, %d sliders)"
          % (float_name, distinct_rows(name, float_name), sliders_shown(name, float_name)))
    check(rows_button(name, float_name) is not None and not is_in_rows(name, float_name),
          "shown again, the rows button of %s shows and is up" % float_name)
    gt.require(set_in_rows(name, float_name, True), "clicked the rows button of %s once more" % float_name)
    ok = yield ("until", lambda: sliders_shown(name, float_name) == 3, 5.0)
    check(ok, "back in rows, %s shows three sliders" % float_name)
    gt.finish()


cm.start(steps())
