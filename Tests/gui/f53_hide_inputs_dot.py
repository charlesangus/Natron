"""A GUI test of Alt+H, Hide inputs: on a Grade it toggles the hidden inputs; on a wired Dot it puts
a Local Link to the Dot's source in the Dot's place, feeding the Dot's outputs, and on a Dot fed by
an anchor a Link to that anchor; one undo brings the Dot and its connections back. A Dot with no
input only has its input hidden, and several selected nodes are handled together.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-hide/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_hide_inputs_dot.py <AppImage or build/fast/App/Natron>'

Shots: f53_hide_dot_before.png, f53_hide_dot_after.png.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import Qt

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

GAP = 300


def outputs_of(source, nodes):
    """(node, input) pairs among nodes that source feeds."""
    return sorted((n.getScriptName(), i) for n in nodes for i in range(n.getMaxInputCount())
                  if fa.input_name(n, i) == source.getScriptName())


def dots():
    return sorted(n.getScriptName() for n in fa.children(fa.DOT_ID))


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    plate = fa.create("Constant", 0, 0)
    grade = fa.create("Grade", 0, GAP)
    require(grade.connectInput(0, plate), "the Constant feeds the Grade")
    dot = fa.create(fa.DOT_ID, 400, GAP)
    require(dot.connectInput(0, plate), "the Constant feeds the Dot")
    blur = fa.create("Blur", 400, 2 * GAP)
    merge = fa.create("Merge", 700, 2 * GAP)
    require(blur.connectInput(0, dot) and merge.connectInput(0, dot), "the Dot feeds a Blur and a Merge")
    lone = fa.create(fa.DOT_ID, 1200, GAP)
    downstream = [grade, blur, merge]
    gt.close_all_panels()
    fa.frame_graph()

    gt.section("Grade")
    fa.select(grade)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: bool(fa.value(grade, "hideInputs")), 5.0)
    check(ok, "Alt+H hides the Grade's inputs")
    check(fa.input_name(grade) == plate.getScriptName(), "the Grade stays connected")
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: not fa.value(grade, "hideInputs"), 5.0)
    check(ok, "a second Alt+H shows them again")

    gt.section("wired Dot")
    dot_name = dot.getScriptName()
    dot_pos = fa.node_centre(dot)
    before_dots = dots()
    fa.select(dot)
    yield from fa.activate()
    gt.shot("f53_hide_dot_before.png")
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: app.getNode(dot_name) is None and len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    check(ok, "the Dot is replaced by a Local Link")
    require(ok, "the replacement happened")
    local = fa.children(fa.LOCAL_LINK_ID)[0]
    check(fa.input_name(local) == plate.getScriptName(), "the Local Link shows the Dot's source (shows %r)" % (fa.input_name(local),))
    fed = outputs_of(local, downstream)
    check(fed == sorted([(blur.getScriptName(), 0), (merge.getScriptName(), 0)]),
          "the Local Link feeds the Dot's outputs (feeds %r)" % (fed,))
    centre = fa.node_centre(local)
    check(abs(centre.x() - dot_pos.x()) <= 2 and abs(centre.y() - dot_pos.y()) <= 2,
          "the Local Link sits where the Dot was (at %r, Dot was at %r)" % ((centre.x(), centre.y()), (dot_pos.x(), dot_pos.y())))
    fa.frame_graph()
    gt.shot("f53_hide_dot_after.png")

    fa.undo()
    ok = yield ("until", lambda: app.getNode(dot_name) is not None and not fa.children(fa.LOCAL_LINK_ID), 5.0)
    check(ok, "one undo brings the Dot back and removes the Local Link")
    dot = app.getNode(dot_name)
    if dot is not None:
        check(fa.input_name(dot) == plate.getScriptName(), "the Dot is fed by the Constant again")
        fed = outputs_of(dot, downstream)
        check(fed == sorted([(blur.getScriptName(), 0), (merge.getScriptName(), 0)]),
              "the Dot feeds the Blur and the Merge again (feeds %r)" % (fed,))
    check(dots() == before_dots, "the Dots are as before (%r, was %r)" % (dots(), before_dots))
    fa.redo()
    ok = yield ("until", lambda: app.getNode(dot_name) is None and len(fa.children(fa.LOCAL_LINK_ID)) == 1, 5.0)
    check(ok, "redo replaces the Dot again")
    fa.undo()
    yield ("until", lambda: app.getNode(dot_name) is not None, 5.0)

    gt.section("Dot fed by an anchor")
    anchor = yield from fa.create_anchor_on(plate, "Plate")
    for link in fa.links_of("Plate"):
        link.setPosition(2000, 2000)
    fed_dot = fa.create(fa.DOT_ID, 1600, GAP)
    require(fed_dot.connectInput(0, anchor), "the anchor feeds a Dot")
    shuffle = fa.create("Grade", 1600, 2 * GAP)
    require(shuffle.connectInput(0, fed_dot), "the Dot feeds a Grade")
    links_before = sorted(n.getScriptName() for n in fa.links_of("Plate"))
    fed_name = fed_dot.getScriptName()
    fa.select(fed_dot)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: app.getNode(fed_name) is None, 5.0)
    check(ok, "the Dot fed by the anchor is replaced")
    new_links = [n for n in fa.links_of("Plate") if n.getScriptName() not in links_before]
    check(len(new_links) == 1, "it became a Link to the anchor (new links %r)" % ([n.getScriptName() for n in new_links],))
    check(not fa.children(fa.LOCAL_LINK_ID), "not a Local Link")
    if new_links:
        check(fa.input_name(new_links[0]) == anchor.getScriptName(), "the Link shows the anchor")
        check(fa.input_name(shuffle) == new_links[0].getScriptName(), "the Link feeds the Dot's output")
    fa.undo()
    ok = yield ("until", lambda: app.getNode(fed_name) is not None, 5.0)
    check(ok, "undo brings that Dot back")

    gt.section("Dot with no input, and several nodes")
    lone_name = lone.getScriptName()
    fa.select(lone, grade)
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: bool(fa.value(grade, "hideInputs")), 5.0)
    check(ok, "with several nodes selected, the Grade's inputs are hidden")
    check(app.getNode(lone_name) is not None, "a Dot with no input stays a Dot")
    check(bool(fa.value(lone, "hideInputs")), "its input is hidden instead")
    report("NOTE nodes %r" % (sorted(n.getScriptName() for n in app.getChildren()),))


fa.start(steps())
