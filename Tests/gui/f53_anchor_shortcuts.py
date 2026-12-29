"""A GUI test of the anchor shortcuts: A creates an anchor on a node, edits a selected anchor and,
with nothing selected, opens Link To Anchor; Alt+A finds an anchor, Alt+Shift+A links to one, Alt+J
jumps from a link to its anchor, Alt+Z and Alt+Shift+Z step back and forward through the view
history, Alt+L cycles an anchor's links and Alt+H toggles a node's hidden inputs. Every anchor
and label shortcut is bound once among the Global, NodeGraph and Nodes (plugin) shortcuts of the
Preferences, and no plugin keeps Shift+M or Shift+B.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    docker exec natron-dev bash -c 'cd <checkout> && \\
        NATRON_GUI_TEST_OUT=build/f53-shortcuts/out GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/f53_anchor_shortcuts.py <AppImage or build/fast/App/Natron>'

Shots: f53_shortcuts_preferences.png.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

from PySide6.QtCore import QMetaObject, Qt
from PySide6.QtGui import QKeySequence
from PySide6.QtWidgets import QApplication, QTreeWidget

import guitest as gt
from guitest import check, report, require

import f53_anchor_common as fa

# Description in the Preferences, key sequence expected there.
ANCHOR_SHORTCUTS = (
    ("Anchor", "A"),
    ("Find Anchor", "Alt+A"),
    ("Link To Anchor", "Alt+Shift+A"),
    ("Jump To Anchor", "Alt+J"),
    ("Cycle Anchor Links", "Alt+L"),
    ("Create Local Link", "Alt+Shift+L"),
    ("Navigate Back", "Alt+Z"),
    ("Navigate Forward", "Alt+Shift+Z"),
    ("Hide inputs", "Alt+H"),
    ("Label Large", "Shift+M"),
    ("Label Medium", "Shift+N"),
    ("Label Small", "Shift+B"),
    ("Append To Label", "Ctrl+M"),
)
# Create Link is reached through A with nothing selected, so it has no key of its own.
UNBOUND = ("Create Anchor", "Create Link")
# Plugin shortcuts (Nodes) fire in the node graph too, so they are where a new graph key collides.
CHECKED_GROUPS = ("Global", "NodeGraph", "Nodes")
# Label Large and Label Small took these from Merge and Blur.
TAKEN_FROM_PLUGINS = ("Shift+M", "Shift+B")


def native(text):
    return QKeySequence(text).toString(QKeySequence.NativeText)


def shortcut_rows(tree):
    """(group, command, shortcut, alternate) for every command under the top-level groups."""
    rows = []

    def walk(item, group):
        if item.childCount() == 0:
            rows.append((group, item.text(0), item.text(1), item.text(2)))
            return
        for i in range(item.childCount()):
            walk(item.child(i), group)

    for i in range(tree.topLevelItemCount()):
        top = tree.topLevelItem(i)
        walk(top, top.text(0))
    return rows


def steps():
    app = fa.natron_app()
    yield from fa.wait_for_graph()

    gt.section("setup")
    constant = fa.create("Constant", 0, 0)
    grade = fa.create("Grade", 0, 300)
    require(grade.connectInput(0, constant), "the Constant feeds the Grade")
    gt.close_all_panels()
    yield ("sleep", fa.SETTLE_MS)

    gt.section("A on a node")
    fa.select(grade)
    yield from fa.activate()
    fa.press(Qt.Key_A)
    ok = yield ("until", lambda: fa.find_dialog("Create Anchor") is not None, 5.0)
    check(ok, "A with a node selected opens the 'Create Anchor' dialog")
    yield from fa.close_dialog("Create Anchor")
    check(not fa.children(fa.ANCHOR_ID), "cancelling creates no anchor")

    anchor = yield from fa.create_anchor_on(constant, "Plate")
    link = fa.links_of("Plate")
    require(len(link) == 1, "the anchor came with one link")
    link = link[0]
    link.setPosition(1500, 1500)
    QApplication.processEvents()

    gt.section("A on an anchor")
    fa.select(anchor)
    yield from fa.activate()
    fa.press(Qt.Key_A)
    ok = yield ("until", lambda: fa.find_dialog("Edit Anchor") is not None, 5.0)
    check(ok, "A with an anchor selected opens the 'Edit Anchor' dialog")
    check(fa.find_dialog("Create Anchor") is None, "it does not offer a second anchor")
    yield from fa.close_dialog("Edit Anchor")

    gt.section("A with nothing selected")
    fa.select()
    yield from fa.activate()
    fa.press(Qt.Key_A)
    ok = yield ("until", lambda: fa.anchor_menu() is not None, 5.0)
    check(ok, "A with nothing selected opens the anchor menu")
    yield from fa.close_anchor_menu()

    for key, modifiers, what in ((Qt.Key_A, Qt.AltModifier, "Alt+A"),
                                 (Qt.Key_A, Qt.AltModifier | Qt.ShiftModifier, "Alt+Shift+A")):
        yield from fa.activate()
        fa.press(key, modifiers)
        ok = yield ("until", lambda: fa.anchor_menu() is not None, 5.0)
        check(ok, "%s opens the anchor menu" % what)
        yield from fa.close_anchor_menu()

    gt.section("Alt+J, Alt+Z, Alt+Shift+Z")
    graph = fa.root_graph()
    fa.select(link)
    graph.centerOn(fa.node_centre(link))
    QApplication.processEvents()
    at_link = graph.mapToScene(graph.viewport().rect().center())
    yield from fa.activate()
    fa.press(Qt.Key_J, Qt.AltModifier)
    ok = yield ("until", lambda: fa.selected_names() == ["Plate"], 5.0)
    check(ok, "Alt+J on a link selects its anchor (selected %r)" % (fa.selected_names(),))
    at_anchor = graph.mapToScene(graph.viewport().rect().center())

    def near(a, b):
        return abs(a.x() - b.x()) <= 30 and abs(a.y() - b.y()) <= 30

    def centre():
        return graph.mapToScene(graph.viewport().rect().center())

    check(not near(at_anchor, at_link), "the jump moved the view")
    fa.press(Qt.Key_Z, Qt.AltModifier)
    ok = yield ("until", lambda: near(centre(), at_link), 5.0)
    check(ok, "Alt+Z goes back to the view at the link")
    fa.press(Qt.Key_Z, Qt.AltModifier | Qt.ShiftModifier)
    ok = yield ("until", lambda: near(centre(), at_anchor), 5.0)
    check(ok, "Alt+Shift+Z goes forward to the view at the anchor")

    gt.section("Alt+L")
    fa.select(anchor)
    yield from fa.activate()
    fa.press(Qt.Key_L, Qt.AltModifier)
    ok = yield ("until", lambda: fa.selected_names() == [link.getScriptName()], 5.0)
    check(ok, "Alt+L on an anchor selects its link (selected %r)" % (fa.selected_names(),))

    gt.section("Alt+H")
    fa.select(grade)
    before = bool(fa.value(grade, "hideInputs"))
    yield from fa.activate()
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: bool(fa.value(grade, "hideInputs")) != before, 5.0)
    check(ok, "Alt+H toggles the Grade's hidden inputs")
    fa.press(Qt.Key_H, Qt.AltModifier)
    ok = yield ("until", lambda: bool(fa.value(grade, "hideInputs")) == before, 5.0)
    check(ok, "a second Alt+H shows them again")

    gt.section("no collisions")
    gui = next(iter(gt.widgets_of("Gui")), None)
    require(gui is not None, "found the Gui widget")
    QMetaObject.invokeMethod(gui, "showSettings")
    ok = yield ("until", lambda: any(w.isVisible() for w in gt.widgets_of("PreferencesPanel")), fa.POLL_TIMEOUT_S)
    require(ok, "the Preferences window opened")
    yield ("sleep", fa.SETTLE_MS)
    prefs = [w for w in gt.widgets_of("PreferencesPanel") if w.isVisible()][0]
    trees = [t for t in prefs.findChildren(QTreeWidget) if t.columnCount() == 3]
    require(len(trees) == 1, "the Preferences have one shortcut table (found %d)" % len(trees))
    rows = shortcut_rows(trees[0])
    groups = sorted(set(r[0] for r in rows))
    report("NOTE shortcut groups: %r" % (groups,))
    checked = [r for r in rows if r[0] in CHECKED_GROUPS]
    check(bool(checked), "the table lists the %r groups" % (CHECKED_GROUPS,))
    # A plugin can share an action's name (the Anchor node), so actions are looked up outside Nodes.
    actions = [r for r in checked if r[0] != "Nodes"]
    for description, expected in ANCHOR_SHORTCUTS:
        mine = [r for r in actions if r[1] == description]
        check(len(mine) == 1, "%r is listed once (found %d)" % (description, len(mine)))
        if not mine:
            continue
        key = native(expected)
        check(mine[0][2] == key, "%r is bound to %s (got %r)" % (description, key, mine[0][2]))
        users = [(r[0], r[1]) for r in checked if key in (r[2], r[3])]
        check(len(users) == 1, "%s is used once among %r (used by %r)" % (key, CHECKED_GROUPS, users))
    check(any(r[0] == "Nodes" and (r[2] or r[3]) for r in checked), "the table lists bound plugin shortcuts under Nodes")
    for text in TAKEN_FROM_PLUGINS:
        key = native(text)
        plugins = [r[1] for r in checked if r[0] == "Nodes" and key in (r[2], r[3])]
        check(not plugins, "no plugin is bound to %s (bound: %r)" % (key, plugins))
    for description in UNBOUND:
        mine = [r for r in actions if r[1] == description]
        check(len(mine) == 1 and not mine[0][2] and not mine[0][3],
              "%r has no key of its own (got %r)" % (description, mine))
    gt.shot("f53_shortcuts_preferences.png")
    prefs.close()
    yield ("sleep", fa.SETTLE_MS)


fa.start(steps())
