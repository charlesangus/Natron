"""A GUI test of the label tools and dot anchors. Label Large, Label Medium (Shift+N) and Label
Small prompt for the first selected node's label: on a Dot they set it at 111, 66 or 33 points and
make the Dot a dot anchor; on a Backdrop or another node only Label Large sets a size (33). Append
To Label (Ctrl+M) adds text to the end. Label Large is Shift+M and Label Small Shift+B, which no
longer create a Merge or a Blur. With nothing selected Label Large, Medium and Small create a
labelled Dot, a dot anchor, as one undo step, and Append To Label does nothing. A dot anchor is
listed among the anchors of Link To Anchor, and a Link to it follows its label. Alt+H on a Link or
Local Link turns it back into a Dot fed by its source, as one undo step.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-label/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_label_dot_anchor.py <AppImage or build/fast/App/Natron>'

Shots: f53_label_dot_anchor.png.
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import QMetaObject, Qt
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QDialogButtonBox, QLineEdit, QListView, QMenu

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

GAP = 300
LABEL = "Label"
APPEND = "Append To Label"
HIDDEN_ANCHOR_MENU = "natronAnchorMenu"
GROUP_PROPERTY = "natronAnchorGroup"
TWIN = "Twin"
SHARED_BACKDROP = "Comp Area"


def plain(html):
    text = re.sub(r"<[^>]*>", " ", html or "")
    return " ".join(text.replace("&amp;", "&").split())


def font_size(html):
    m = re.search(r'<font size="(\d+)"', html or "")
    return int(m.group(1)) if m else None


def is_dot_anchor(node):
    return bool(fa.value(node, "dotAnchor"))


def no_dialog():
    return fa.find_dialog(LABEL) is None and fa.find_dialog(APPEND) is None


def label_with(trigger, text, title=LABEL):
    """Runs trigger, which opens the label prompt, types text and accepts it."""
    yield from fa.activate()
    trigger()
    ok = yield ("until", lambda: fa.find_dialog(title) is not None, 5.0)
    require(ok, "the %r prompt opens" % title)
    fa.dialog_field(title).setText(text)
    QApplication.processEvents()
    fa.dialog_press(title, QDialogButtonBox.Ok)
    ok = yield ("until", lambda: fa.find_dialog(title) is None, 5.0)
    require(ok, "the %r prompt closes" % title)


def invoke(slot):
    return lambda: QMetaObject.invokeMethod(fa.root_graph(), slot)


def key(k, modifiers):
    return lambda: fa.press(k, modifiers)


def menu_entries():
    menu = fa.main_window().findChild(QMenu, HIDDEN_ANCHOR_MENU)
    if menu is None:
        return []
    return [(a.text(), a.property(GROUP_PROPERTY), a) for a in menu.actions()]


menu_keepalive = []


def menu_rows():
    """The rows the anchor menu lists, as the core shows them."""
    menu = fa.anchor_menu()
    if menu is None:
        return []
    # A child wrapper dies with the parent wrapper, so the menu wrapper must outlive the list.
    menu_keepalive[:] = [menu]
    model = menu.findChild(QListView, fa.ANCHOR_MENU_LIST).model()
    return [model.data(model.index(i, 0)) for i in range(model.rowCount())]


def pick_row(query, row):
    """Opens Find Anchor, filters on query and clicks the given row; returns the rows it listed."""
    fa.select()
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "findAnchor")
    ok = yield ("until", lambda: fa.anchor_menu() is not None, 10.0)
    require(ok, "Find Anchor opens the anchor menu")
    yield ("sleep", 200)
    menu = fa.anchor_menu()
    menu_keepalive[:] = [menu]
    field = menu.findChild(QLineEdit, fa.ANCHOR_MENU_FILTER)
    field.clear()
    QTest.keyClicks(field, query)
    QApplication.processEvents()
    rows = menu_rows()
    require(len(rows) > row, "the menu lists row %d for %r (%r)" % (row, query, rows))
    lst = menu.findChild(QListView, fa.ANCHOR_MENU_LIST)
    QTest.mouseClick(lst.viewport(), Qt.LeftButton, Qt.NoModifier, lst.visualRect(lst.model().index(row, 0)).center())
    QApplication.processEvents()
    ok = yield ("until", lambda: fa.anchor_menu() is None, 5.0)
    require(ok, "a click acts and closes the menu")
    return rows


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    plate = fa.create("Constant", 0, 0)
    dot = fa.create(fa.DOT_ID, 0, GAP)
    require(dot.connectInput(0, plate), "the Constant feeds the Dot")
    big = fa.create(fa.DOT_ID, 400, GAP)
    small = fa.create(fa.DOT_ID, 800, GAP)
    grade = fa.create("Grade", 1200, GAP)
    backdrop = fa.create("Backdrop", 1600, 0)
    gt.close_all_panels()
    fa.frame_graph()

    gt.section("nothing selected")
    fa.select()
    yield from fa.activate()
    before = sorted(n.getScriptName() for n in app.getChildren())
    for name, trigger in (("Ctrl+M", key(Qt.Key_M, Qt.ControlModifier)), ("Append To Label", invoke("appendToLabel"))):
        yield from fa.activate()
        trigger()
        yield ("sleep", 300)
        check(no_dialog(), "%s with nothing selected opens no prompt" % name)
        check(sorted(n.getScriptName() for n in app.getChildren()) == before, "%s with nothing selected creates no node" % name)

    def new_nodes():
        return [n for n in app.getChildren() if n.getScriptName() not in before]

    for name, trigger, size in (("Label Large", invoke("labelLarge"), 111),
                                ("Label Medium (Shift+N)", key(Qt.Key_N, Qt.ShiftModifier), 66),
                                ("Label Small", invoke("labelSmall"), 33),
                                ("Label Large (Shift+M)", key(Qt.Key_M, Qt.ShiftModifier), 111),
                                ("Label Small (Shift+B)", key(Qt.Key_B, Qt.ShiftModifier), 33)):
        fa.select()
        yield from label_with(trigger, "Fresh")
        created = new_nodes()
        check(len(created) == 1 and created[0].getPluginID() == fa.DOT_ID,
              "%s with nothing selected creates one Dot, not a Merge or a Blur (%r)" % (name, [n.getScriptName() for n in created]))
        if len(created) == 1:
            html = fa.value(created[0], "label")
            check(plain(html) == "Fresh" and font_size(html) == size, "labelled Fresh at %d points (%r)" % (size, html))
            check(is_dot_anchor(created[0]), "the new Dot is a dot anchor")
            fa.undo()
            ok = yield ("until", lambda: not new_nodes(), 5.0)
            check(ok, "one undo removes the Dot")
            fa.redo()
            ok = yield ("until", lambda: len(new_nodes()) == 1, 5.0)
            check(ok, "redo brings it back")
            fa.undo()
            ok = yield ("until", lambda: not new_nodes(), 5.0)
            require(ok, "the Dot is removed again")

    gt.section("cancelling the prompt with nothing selected")
    for name, trigger in (("Label Large", invoke("labelLarge")), ("Label Small (Shift+B)", key(Qt.Key_B, Qt.ShiftModifier))):
        fa.select()
        yield from fa.activate()
        trigger()
        ok = yield ("until", lambda: fa.find_dialog(LABEL) is not None, 5.0)
        require(ok, "the %r prompt opens" % LABEL)
        fa.dialog_field(LABEL).setText("Never")
        fa.dialog_press(LABEL, QDialogButtonBox.Cancel)
        ok = yield ("until", lambda: fa.find_dialog(LABEL) is None, 5.0)
        require(ok, "the prompt closes")
        yield ("sleep", 300)
        check(not new_nodes(), "cancelling %s creates nothing" % name)

    gt.section("Label Medium on a Dot (Shift+N)")
    fa.select(dot)
    yield from label_with(key(Qt.Key_N, Qt.ShiftModifier), "Plate")
    html = fa.value(dot, "label")
    check(plain(html) == "Plate", "the Dot's label reads Plate (%r)" % (html,))
    check(font_size(html) == 66, "at 66 points (%r)" % (font_size(html),))
    check(is_dot_anchor(dot), "the Dot is a dot anchor")
    check(bool(fa.value(dot, "anchorId")), "with an anchor ID")
    fa.undo()
    ok = yield ("until", lambda: not is_dot_anchor(dot) and plain(fa.value(dot, "label")) == "", 5.0)
    check(ok, "one undo clears the label and the promotion")
    fa.redo()
    ok = yield ("until", lambda: is_dot_anchor(dot) and plain(fa.value(dot, "label")) == "Plate", 5.0)
    check(ok, "redo labels and promotes it again")

    gt.section("Label Large and Label Small on Dots")
    fa.select(big)
    yield from label_with(invoke("labelLarge"), "Big")
    check(font_size(fa.value(big, "label")) == 111, "Label Large sets 111 points (%r)" % (fa.value(big, "label"),))
    check(is_dot_anchor(big), "and promotes the Dot")
    fa.select(small)
    yield from label_with(invoke("labelSmall"), "Small")
    check(font_size(fa.value(small, "label")) == 33, "Label Small sets 33 points (%r)" % (fa.value(small, "label"),))
    check(is_dot_anchor(small), "and promotes the Dot")

    gt.section("Append To Label (Ctrl+M)")
    fa.select(dot)
    yield from label_with(key(Qt.Key_M, Qt.ControlModifier), "_v2", APPEND)
    html = fa.value(dot, "label")
    check(plain(html) == "Plate_v2", "the text is added to the end (%r)" % (html,))
    check(font_size(html) == 66, "in the size it had (%r)" % (font_size(html),))

    gt.section("Backdrop and another node")
    fa.select(backdrop)
    yield from label_with(invoke("labelLarge"), "Comp")
    html = fa.value(backdrop, "Label")
    check(plain(html) == "Comp" and font_size(html) == 33, "Label Large sets a Backdrop's text at 33 points (%r)" % (html,))
    fa.select(backdrop)
    yield from label_with(invoke("labelSmall"), "Comp Area")
    html = fa.value(backdrop, "Label")
    check(plain(html) == "Comp Area" and font_size(html) == 33, "Label Small keeps the Backdrop's size (%r)" % (html,))
    fa.select(grade)
    yield from label_with(key(Qt.Key_N, Qt.ShiftModifier), "Grade note")
    html = fa.value(grade, "label")
    check(plain(html) == "Grade note" and font_size(html) is None, "Label Medium sets a Grade's label with no size (%r)" % (html,))
    check(fa.value(grade, "dotAnchor") is None, "a Grade has nothing to promote")

    gt.section("dot anchor in Link To Anchor")
    fa.select()
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "linkToAnchor")
    ok = yield ("until", lambda: fa.anchor_menu() is not None, 10.0)
    require(ok, "the anchor menu opens")
    entries = menu_entries()
    report("NOTE anchor menu %r" % ([(t, g) for t, g, _ in entries],))
    chosen = [a for t, g, a in entries if t == "Plate_v2" and g == "Anchors"]
    check(len(chosen) == 1, "the dot anchor is listed among the anchors")
    check(any(t == "Big" for t, _, _ in entries), "every dot anchor is listed")
    yield from fa.close_anchor_menu()
    require(chosen, "the dot anchor can be chosen")
    chosen[0].trigger()
    QApplication.processEvents()
    ok = yield ("until", lambda: len(fa.links_of("Plate_v2")) == 1, 5.0)
    check(ok, "choosing it creates a Link named after its label")
    require(ok, "the Link exists")
    link = fa.links_of("Plate_v2")[0]
    check(fa.input_name(link) == dot.getScriptName(), "the Link is fed by the dot anchor")
    link.setPosition(0, 3 * GAP)
    downstream = fa.create("Grade", 0, 4 * GAP)
    require(downstream.connectInput(0, link), "the Link feeds a Grade")

    gt.section("a Link follows its dot anchor's label")
    fa.select(dot)
    yield from label_with(key(Qt.Key_N, Qt.ShiftModifier), "Hero")
    ok = yield ("until", lambda: fa.value(link, "anchorName") == "Hero", 5.0)
    check(ok, "the Link takes the new label (%r)" % (fa.value(link, "anchorName"),))
    check(plain(fa.value(link, "label")).endswith("Hero"), "and shows it (%r)" % (fa.value(link, "label"),))
    fa.frame_graph()
    gt.shot("f53_label_dot_anchor.png")

    gt.section("Alt+H on a Link")
    link_name = link.getScriptName()
    dots_before = set(n.getScriptName() for n in fa.children(fa.DOT_ID))
    fa.select(link)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: app.getNode(link_name) is None, 5.0)
    check(ok, "Alt+H removes the Link")
    new_dots = [n for n in fa.children(fa.DOT_ID) if n.getScriptName() not in dots_before]
    check(len(new_dots) == 1, "and puts a Dot in its place (new %r)" % ([n.getScriptName() for n in new_dots],))
    if new_dots:
        check(fa.input_name(new_dots[0]) == dot.getScriptName(), "the Dot is fed by the dot anchor")
        check(fa.input_name(downstream) == new_dots[0].getScriptName(), "and feeds the Link's output")
        check(not is_dot_anchor(new_dots[0]), "it is a plain Dot")
    fa.undo()
    ok = yield ("until", lambda: app.getNode(link_name) is not None, 5.0)
    check(ok, "one undo brings the Link back")
    check(fa.input_name(downstream) == link_name, "feeding the Grade again")

    gt.section("Alt+H round trip on a plain Dot")
    wired = fa.create(fa.DOT_ID, 2400, GAP)
    require(wired.connectInput(0, plate), "the Constant feeds a plain Dot")
    out = fa.create("Grade", 2400, 2 * GAP)
    require(out.connectInput(0, wired), "the Dot feeds a Grade")
    wired_name = wired.getScriptName()
    fa.select(wired)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: app.getNode(wired_name) is None and len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    check(ok, "Alt+H turns the Dot into a Local Link")
    require(ok, "the Local Link exists")
    local = fa.children(fa.LOCAL_LINK_ID)[0]
    local_name = local.getScriptName()
    dots_before = set(n.getScriptName() for n in fa.children(fa.DOT_ID))
    fa.select(local)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: app.getNode(local_name) is None, 5.0)
    check(ok, "a second Alt+H removes the Local Link")
    new_dots = [n for n in fa.children(fa.DOT_ID) if n.getScriptName() not in dots_before]
    check(len(new_dots) == 1, "and brings a Dot back")
    if new_dots:
        check(fa.input_name(new_dots[0]) == plate.getScriptName(), "fed by the Constant")
        check(fa.input_name(out) == new_dots[0].getScriptName(), "feeding the Grade")
    fa.undo()
    ok = yield ("until", lambda: app.getNode(local_name) is not None and fa.input_name(out) == local_name, 5.0)
    check(ok, "one undo brings the Local Link back, feeding the Grade")
    fa.undo()
    ok = yield ("until", lambda: app.getNode(wired_name) is not None and fa.input_name(out) == wired_name, 5.0)
    check(ok, "a second undo brings the first Dot back")

    gt.section("dot anchors sharing a label, Backdrops sharing a first line")
    twins = [fa.create(fa.DOT_ID, 3000 + i * 400, GAP) for i in range(2)]
    for twin in twins:
        fa.select(twin)
        yield from label_with(invoke("labelSmall"), TWIN)
        check(is_dot_anchor(twin), "%s is a dot anchor" % twin.getScriptName())
    shared = fa.create("Backdrop", 3000, 3 * GAP)
    fa.select(shared)
    yield from label_with(invoke("labelLarge"), SHARED_BACKDROP)
    for text, nodes in ((TWIN, twins), (SHARED_BACKDROP, [backdrop, shared])):
        names = sorted(n.getScriptName() for n in nodes)
        picked = []
        for row in range(2):
            rows = yield from pick_row(text.split()[0], row)
            check(len([r for r in rows if r.startswith(text)]) == 2, "both %r items are listed (%r)" % (text, rows))
            picked += fa.selected_names()
        check(sorted(picked) == names, "each %r item can be chosen (picked %r, want %r)" % (text, picked, names))

    gt.section("a dot anchor keeps its input on Alt+H")
    dot_name = dot.getScriptName()
    fa.select(dot)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    yield ("sleep", 300)
    check(app.getNode(dot_name) is not None, "the dot anchor is not replaced by a link")
    report("NOTE nodes %r" % (sorted(n.getScriptName() for n in app.getChildren()),))


fa.start(steps())
