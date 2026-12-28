"""A GUI test of anchor behaviour: the anchor menu opened by A (nothing selected) and Alt+A starts
with an empty filter every time; an anchor made on a node in a Backdrop is named after the
Backdrop's label rather than its script name; a dot anchor copied alone pastes as a Link to it; an
Anchor's title is drawn in the font size its Node tab label sets, a little larger than a regular
node's by default; and a node a Local Link reads from carries the anchor badge until its last
Local Link is deleted.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/m1133-anchor/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/m1133_anchor_round2.py <AppImage or build/fast/App/Natron>'

Shots: m1133-anchor-text-size.png, m1133-anchor-badge.png.
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import Q_ARG, Q_RETURN_ARG, QMetaObject, Qt
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QDialogButtonBox, QLineEdit

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

GAP = 300
LABEL = "Label"
BACKDROP_LABEL = "Plates"
DOT_LABEL = "Hero"
ANCHOR_NAME = "CleanPlate"
DEFAULT_ANCHOR_POINTS = 15
LARGER_POINTS = 24
QUERY = "zz"
POINT_TOLERANCE = 1.0
MIN_TITLE_RATIO = 1.2
MAX_TITLE_RATIO = 1.6
TEXT_SHOT_AT = (5000, -2000)
BADGE_SHOT_AT = (5000, 2000)
PROJECT_NAME = "m1133-anchor-round2.ntpz"

menu_keepalive = []


def hook(method, node, returns="QVariantList"):
    return QMetaObject.invokeMethod(fa.root_graph(), method, Qt.DirectConnection, Q_RETURN_ARG(returns),
                                    Q_ARG(str, node.getScriptName()))


def label_points(node):
    return hook("nodeLabelPointSize", node, "double")


def badge_shown(node):
    for r in hook("nodeDecorationRects", node) or []:
        if str(r[0]) == "badge:anchorTarget":
            return bool(r[1])
    return None


def menu_filter():
    menu = fa.anchor_menu()
    if menu is None:
        return None
    # A child wrapper dies with the parent wrapper, so the menu wrapper must outlive the field.
    menu_keepalive[:] = [menu]
    return menu.findChild(QLineEdit, fa.ANCHOR_MENU_FILTER)


def font_size(html):
    m = re.search(r'<font size="(\d+)"', html or "")
    return int(m.group(1)) if m else None


def open_menu(key, modifiers, what):
    fa.select()
    yield from fa.activate()
    fa.press(key, modifiers)
    ok = yield ("until", lambda: menu_filter() is not None, 5.0)
    require(ok, "%s opens the anchor menu" % what)
    yield ("sleep", 200)
    return menu_filter()


def zoom_one_on(*nodes):
    graph = fa.root_graph()
    graph.resetTransform()
    centres = [fa.node_centre(n) for n in nodes]
    x = sum(c.x() for c in centres) / len(centres)
    y = sum(c.y() for c in centres) / len(centres)
    graph.centerOn(x, y)
    QApplication.processEvents()


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    backdrop = fa.create("Backdrop", -100, -100)
    backdrop.setSize(700, 500)
    backdrop.setScriptName("Backdrop1")
    body = backdrop.getParam("Label")
    require(body is not None, "the Backdrop has a Label parameter")
    body.setValue(BACKDROP_LABEL)
    plate = fa.create("Constant", 100, 100)
    gt.close_all_panels()
    fa.frame_graph()
    yield ("sleep", fa.SETTLE_MS)

    gt.section("anchors in a Backdrop are named after its label")
    fa.select(plate)
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "createAnchor")
    ok = yield ("until", lambda: fa.find_dialog("Create Anchor") is not None, 5.0)
    require(ok, "the 'Create Anchor' dialog opens")
    suggested = fa.dialog_field("Create Anchor").text()
    check(suggested.startswith(BACKDROP_LABEL + "_"),
          "the suggested name starts with the Backdrop's label %r, not its name (got %r)" % (BACKDROP_LABEL, suggested))
    check(not suggested.startswith("Backdrop1"), "the Backdrop's script name is not used (got %r)" % (suggested,))
    fa.dialog_field("Create Anchor").setText(ANCHOR_NAME)
    QApplication.processEvents()
    fa.dialog_press("Create Anchor", QDialogButtonBox.Ok)
    ok = yield ("until", lambda: app.getNode(ANCHOR_NAME) is not None and fa.find_dialog("Create Anchor") is None, fa.POLL_TIMEOUT_S)
    require(ok, "the anchor %s exists" % ANCHOR_NAME)
    yield ("sleep", fa.SETTLE_MS)
    anchor = app.getNode(ANCHOR_NAME)
    for link in fa.links_of(ANCHOR_NAME):
        link.setPosition(1500, 1500)
    anchor.setPosition(1000, 0)
    QApplication.processEvents()

    gt.section("the anchor menu always opens blank")
    for key, modifiers, what in ((Qt.Key_A, Qt.NoModifier, "A"),
                                 (Qt.Key_A, Qt.AltModifier, "Alt+A"),
                                 (Qt.Key_A, Qt.AltModifier, "Alt+A again"),
                                 (Qt.Key_A, Qt.NoModifier, "A again")):
        field = yield from open_menu(key, modifiers, what)
        check(field.text() == "", "%s opens with an empty filter (got %r)" % (what, field.text()))
        QTest.keyClicks(field, QUERY)
        QApplication.processEvents()
        check(menu_filter().text() == QUERY, "typing into the filter after %s takes (got %r)" % (what, menu_filter().text()))
        yield from fa.close_anchor_menu()

    gt.section("a copied dot anchor pastes as a Link")
    fa.select()
    yield from fa.activate()
    fa.press(Qt.Key_N, Qt.ShiftModifier)
    ok = yield ("until", lambda: fa.find_dialog(LABEL) is not None, 5.0)
    require(ok, "Shift+N opens the label prompt")
    fa.dialog_field(LABEL).setText(DOT_LABEL)
    QApplication.processEvents()
    fa.dialog_press(LABEL, QDialogButtonBox.Ok)
    ok = yield ("until", lambda: fa.find_dialog(LABEL) is None and
                any(fa.value(d, "dotAnchor") for d in fa.children(fa.DOT_ID)), 5.0)
    require(ok, "Shift+N with nothing selected makes a dot anchor")
    dot = [d for d in fa.children(fa.DOT_ID) if fa.value(d, "dotAnchor")][0]
    dot.setPosition(0, 2 * GAP)
    require(dot.connectInput(0, plate), "the Constant feeds the dot anchor")
    fa.select(dot)
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "copySelectedNodes")
    QApplication.processEvents()
    yield ("sleep", 200)
    fa.select()
    yield from fa.activate()
    before = set(n.getScriptName() for n in app.getChildren())

    def added():
        return [n for n in app.getChildren() if n.getScriptName() not in before]

    QMetaObject.invokeMethod(fa.root_graph(), "pasteNodeClipBoards")
    ok = yield ("until", lambda: len(added()) >= 1, 5.0)
    require(ok, "the paste added a node")
    yield ("sleep", fa.SETTLE_MS)
    new = added()
    check(len(new) == 1 and new[0].getPluginID() == fa.LINK_ID,
          "the paste made one Link, not a second dot anchor (%r)" % ([(n.getScriptName(), n.getPluginID()) for n in new],))
    if len(new) == 1 and new[0].getPluginID() == fa.LINK_ID:
        pasted = new[0]
        check(fa.value(pasted, "anchorName") == DOT_LABEL, "the Link names the dot anchor (got %r)" % (fa.value(pasted, "anchorName"),))
        check(fa.input_name(pasted) == dot.getScriptName(), "the Link is fed by the dot anchor (got %r)" % (fa.input_name(pasted),))
        check(not (pasted.getPersistentMessage() or ""), "the Link has no warning (got %r)" % (pasted.getPersistentMessage(),))
        pasted.setPosition(0, 3 * GAP)
    check(not [d for d in fa.children(fa.DOT_ID) if fa.value(d, "dotAnchor") and d.getScriptName() != dot.getScriptName()],
          "no second dot anchor exists")

    gt.section("an anchor's title follows its Node tab label size")
    # A clear stretch of graph with no input keeps any pipe out of the text-size shot.
    anchor.disconnectInput(0)
    anchor.setPosition(*TEXT_SHOT_AT)
    regular = fa.create("Grade", TEXT_SHOT_AT[0] + GAP + GAP // 3, TEXT_SHOT_AT[1])
    QApplication.processEvents()
    yield ("sleep", fa.SETTLE_MS)
    anchor_label = fa.value(anchor, "label")
    check(font_size(anchor_label) == DEFAULT_ANCHOR_POINTS,
          "the anchor's label knob defaults to %d points (got %r)" % (DEFAULT_ANCHOR_POINTS, anchor_label))
    regular_points = label_points(regular)
    anchor_points = label_points(anchor)
    report("NOTE drawn title points: anchor %r, regular node %r" % (anchor_points, regular_points))
    check(abs(anchor_points - DEFAULT_ANCHOR_POINTS) < POINT_TOLERANCE,
          "the anchor's title is drawn at %d points (got %r)" % (DEFAULT_ANCHOR_POINTS, anchor_points))
    ratio = anchor_points / regular_points if regular_points > 0 else 0.
    check(MIN_TITLE_RATIO <= ratio <= MAX_TITLE_RATIO,
          "the anchor's title is drawn %.1f-%.1f times a regular node's name (got %.2f: %r vs %r)"
          % (MIN_TITLE_RATIO, MAX_TITLE_RATIO, ratio, anchor_points, regular_points))
    gt.close_all_panels()
    fa.select()
    zoom_one_on(anchor, regular)
    yield ("sleep", fa.SETTLE_MS)
    gt.shot("m1133-anchor-text-size.png")
    anchor.getParam("label").setValue('<font size="%d"></font>' % LARGER_POINTS)
    ok = yield ("until", lambda: abs(label_points(anchor) - LARGER_POINTS) < POINT_TOLERANCE, 5.0)
    check(ok, "setting the label to %d points redraws the title at that size (got %r)" % (LARGER_POINTS, label_points(anchor)))
    check(anchor.getScriptName() == ANCHOR_NAME, "and the anchor keeps its name")

    gt.section("a node a Local Link reads from carries the anchor badge")
    feeder = fa.create("Grade", BADGE_SHOT_AT[0], BADGE_SHOT_AT[1] + 4 * GAP)
    consumer = fa.create("Grade", BADGE_SHOT_AT[0] + GAP, BADGE_SHOT_AT[1] + 4 * GAP)
    require(consumer.connectInput(0, feeder), "a Grade feeds another Grade")
    grade = fa.create("Grade", *BADGE_SHOT_AT)
    QApplication.processEvents()
    check(badge_shown(grade) is False, "without a Local Link the Grade has no anchor badge (got %r)" % (badge_shown(grade),))
    fa.select(grade)
    yield from fa.activate()
    QMetaObject.invokeMethod(fa.root_graph(), "createLocalLink")
    ok = yield ("until", lambda: len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    require(ok, "Create Local Link on the Grade makes a Local Link")
    local = fa.children(fa.LOCAL_LINK_ID)[0]
    local_name = local.getScriptName()
    require(fa.input_name(local) == grade.getScriptName(), "the Local Link reads the Grade (got %r)" % (fa.input_name(local),))
    local.setPosition(BADGE_SHOT_AT[0] + GAP, BADGE_SHOT_AT[1])
    fa.select()
    ok = yield ("until", lambda: badge_shown(grade) is True, 5.0)
    check(ok, "the Grade shows the anchor badge")
    check(badge_shown(feeder) is False, "a node feeding only a regular input has none")
    check(badge_shown(local) is False, "the Local Link itself has none")
    badge = [r for r in hook("nodeDecorationRects", grade) or [] if str(r[0]) == "badge:anchorTarget"]
    report("NOTE anchor badge rect: %r" % ([list(r) for r in badge],))
    gt.close_all_panels()
    zoom_one_on(grade, local)
    yield ("sleep", fa.SETTLE_MS)
    gt.shot("m1133-anchor-badge.png")

    local.disconnectInput(0)
    QApplication.processEvents()
    check(fa.input_name(local) == grade.getScriptName() and badge_shown(grade) is True,
          "the Local Link's locked input refuses a Python disconnect, so the badge stays")

    fa.select(local)
    yield from fa.activate()
    fa.press(Qt.Key_Backspace)
    ok = yield ("until", lambda: app.getNode(local_name) is None, 5.0)
    require(ok, "Backspace deletes the selected Local Link")
    ok = yield ("until", lambda: badge_shown(grade) is False, 5.0)
    check(ok, "deleting the last Local Link removes the badge")
    fa.undo()
    ok = yield ("until", lambda: app.getNode(local_name) is not None, 5.0)
    require(ok, "undo restores the Local Link")
    restored = app.getNode(local_name)
    check(fa.input_name(restored) == grade.getScriptName(), "the restored Local Link reads the Grade (got %r)" % (fa.input_name(restored),))
    ok = yield ("until", lambda: badge_shown(grade) is True, 5.0)
    check(ok, "undoing the delete brings the badge back")
    fa.redo()
    ok = yield ("until", lambda: app.getNode(local_name) is None and badge_shown(grade) is False, 5.0)
    check(ok, "redoing the delete removes the badge again")

    gt.section("a node two Local Links read keeps the badge until the last one is deleted")
    grade_name = grade.getScriptName()

    def make_local_link():
        known = set(n.getScriptName() for n in fa.children(fa.LOCAL_LINK_ID))
        fa.select(grade)
        yield from fa.activate()
        QMetaObject.invokeMethod(fa.root_graph(), "createLocalLink")
        made = yield ("until", lambda: len(fa.children(fa.LOCAL_LINK_ID)) == len(known) + 1, 5.0)
        require(made, "Create Local Link on the Grade makes another Local Link")
        fresh = [n for n in fa.children(fa.LOCAL_LINK_ID) if n.getScriptName() not in known][0]
        fresh.setPosition(BADGE_SHOT_AT[0] + GAP, BADGE_SHOT_AT[1] + len(known) * GAP // 2)
        return fresh.getScriptName()

    first_name = yield from make_local_link()
    second_name = yield from make_local_link()
    ok = yield ("until", lambda: badge_shown(grade) is True, 5.0)
    check(ok, "two Local Links on the Grade show the badge")
    fa.select(app.getNode(first_name))
    yield from fa.activate()
    fa.press(Qt.Key_Backspace)
    ok = yield ("until", lambda: app.getNode(first_name) is None, 5.0)
    require(ok, "Backspace deletes the first Local Link")
    yield ("sleep", fa.SETTLE_MS)
    check(badge_shown(grade) is True, "the badge stays while one Local Link still reads the Grade")
    fa.select(app.getNode(second_name))
    yield from fa.activate()
    fa.press(Qt.Key_Backspace)
    ok = yield ("until", lambda: app.getNode(second_name) is None, 5.0)
    require(ok, "Backspace deletes the second Local Link")
    ok = yield ("until", lambda: badge_shown(grade) is False, 5.0)
    check(ok, "the badge goes with the second delete")

    gt.section("the badge survives saving and reloading the project")
    yield from make_local_link()
    ok = yield ("until", lambda: badge_shown(grade) is True, 5.0)
    require(ok, "a new Local Link brings the badge back")
    path = os.path.join(gt.OUT, PROJECT_NAME)
    require(app.saveProjectAs(path), "save the project to " + path)
    require(app.resetProject(), "reset the project")
    yield ("sleep", fa.SETTLE_MS)
    reloaded = app.loadProject(path)
    require(reloaded is not None, "reopen " + path)
    ok = yield ("until", lambda: reloaded.getNode(grade_name) is not None, 10.0)
    require(ok, "the Grade is back after reopening")
    ok = yield ("until", lambda: fa.root_graph() is not None and badge_shown(reloaded.getNode(grade_name)) is True, 10.0)
    check(ok, "the reloaded Grade shows the anchor badge")


fa.start(steps())
