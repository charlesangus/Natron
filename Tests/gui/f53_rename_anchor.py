"""A GUI test of N, the rename shortcut: on a Grade it opens the rename field active with the name
selected, so typing replaces the name and Enter applies it; on an anchor it opens Edit Anchor, the
anchor's links follow the new name, and undo restores the old name on the anchor and its links.
Each step reports which part failed (dialog not shown, not active, text not selected, key
swallowed, rename refused).

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-rename/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_rename_anchor.py <AppImage or build/fast/App/Natron>'

Shots: f53_rename_field.png, f53_rename_anchor.png.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import Qt
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QDialogButtonBox, QLineEdit

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa


def rename_dialog():
    for w in gt.widgets_of("EditNodeNameDialog"):
        try:
            if w.isVisible():
                return w
        except RuntimeError:
            continue
    return None


_keepalive = []


def rename_field():
    """A child wrapper dies with its parent's wrapper, so the dialog's wrapper outlives the call."""
    d = rename_dialog()
    _keepalive[:] = [d]
    fields = d.findChildren(QLineEdit) if d is not None else []
    return fields[0] if fields else None


def link_names(anchor_name):
    return sorted(n.getScriptName() for n in fa.links_of(anchor_name))


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    constant = fa.create("Constant", 0, 0)
    grade = fa.create("Grade", 0, 300)
    require(grade.connectInput(0, constant), "the Constant feeds the Grade")
    anchor = yield from fa.create_anchor_on(constant, "Plate")
    links = link_names("Plate")
    require(len(links) == 1, "the anchor came with one link (got %r)" % (links,))
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)

    gt.section("N on a Grade")
    old_label = grade.getLabel()
    fa.select(grade)
    yield from fa.activate()
    fa.press(Qt.Key_N)
    ok = yield ("until", lambda: rename_dialog() is not None, 5.0)
    check(ok, "step 'shown': N on a Grade shows the rename field")
    if ok:
        ok = yield ("until", lambda: rename_dialog() is not None and rename_dialog().isActiveWindow(), 5.0)
        check(ok, "step 'active': the rename field's window is active")
        field = rename_field()
        check(field is not None and field.hasFocus(), "step 'focus': the field has the keyboard focus")
        check(field is not None and field.selectedText() == old_label,
              "step 'selected': the whole name is selected (selected %r)" % (field.selectedText() if field else None,))
        gt.shot("f53_rename_field.png")
        QTest.keyClicks(QApplication.focusWidget(), "Look")
        QApplication.processEvents()
        field = rename_field()
        check(field is not None and field.text() == "Look",
              "step 'typed': typing replaces the name (field holds %r)" % (field.text() if field else None,))
        if rename_dialog() is not None:
            QTest.keyClick(QApplication.focusWidget(), Qt.Key_Return)
            QApplication.processEvents()
        ok = yield ("until", lambda: rename_dialog() is None, 5.0)
        check(ok, "step 'closed': Enter closes the rename field")
        ok = yield ("until", lambda: grade.getLabel() == "Look", 5.0)
        check(ok, "step 'renamed': the Grade is renamed (label %r)" % (grade.getLabel(),))
        # Without a rename the newest undo entry is the anchor's creation, which the next section needs.
        if ok:
            fa.undo()
            ok = yield ("until", lambda: grade.getLabel() == old_label, 5.0)
            check(ok, "undo restores the Grade's name (label %r)" % (grade.getLabel(),))

    gt.section("N on an anchor")
    fa.select(anchor)
    yield from fa.activate()
    fa.press(Qt.Key_N)
    ok = yield ("until", lambda: fa.find_dialog("Edit Anchor") is not None, 5.0)
    check(ok, "step 'edit anchor': N on an anchor opens the 'Edit Anchor' dialog")
    check(rename_dialog() is None, "it does not open the plain rename field")
    require(ok, "the 'Edit Anchor' dialog is up")
    field = fa.dialog_field("Edit Anchor")
    check(field.text() == "Plate", "the dialog holds the anchor's name (got %r)" % (field.text(),))
    field.setText("Hero")
    QApplication.processEvents()
    gt.shot("f53_rename_anchor.png")
    fa.dialog_press("Edit Anchor", QDialogButtonBox.Ok)
    ok = yield ("until", lambda: fa.find_dialog("Edit Anchor") is None, 5.0)
    check(ok, "the dialog closes")
    ok = yield ("until", lambda: value_name(anchor) == "Hero", 5.0)
    check(ok, "the anchor is renamed (named %r)" % (value_name(anchor),))
    ok = yield ("until", lambda: link_names("Hero") == links and not link_names("Plate"), 5.0)
    check(ok, "the link follows the rename (Hero: %r, Plate: %r)" % (link_names("Hero"), link_names("Plate")))
    for name in links:
        link = app.getNode(name)
        check(link is not None and fa.input_name(link) == anchor.getScriptName(),
              "%s still shows the anchor" % name)

    fa.undo()
    ok = yield ("until", lambda: value_name(anchor) == "Plate" and link_names("Plate") == links, 5.0)
    check(ok, "undo restores the anchor's name and its links (anchor %r, Plate: %r)"
          % (value_name(anchor), link_names("Plate")))
    fa.redo()
    ok = yield ("until", lambda: value_name(anchor) == "Hero" and link_names("Hero") == links, 5.0)
    check(ok, "redo renames them again")
    report("NOTE anchor script name %s, label %r" % (anchor.getScriptName(), anchor.getLabel()))


def value_name(anchor):
    """An anchor's name is its script name, which its links carry in anchorName."""
    return anchor.getScriptName()


fa.start(steps())
