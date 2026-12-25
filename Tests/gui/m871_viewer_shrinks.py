"""The 3D viewer's side bars fold what does not fit behind a "»" button, so the viewer pane can shrink.

Graph: a GeoPrimitive into the Viewer, so the display bar's marker toggles are enabled. The script checks:
  - at the default layout the viewer tab is taller than PANE_HEIGHT and neither side bar shows its "»" button
    (screenshot m871_default);
  - with the viewer pane set to PANE_HEIGHT px high through its vertical splitter, the viewer tab is at most
    that high, the display bar shows "»", and the overflow menu lists the Normals toggle among its entries
    (screenshot m871_pane_250);
  - triggering Normals from the overflow menu changes the checked state of the very action the bar's Normals
    button is driven by, and the button follows; triggering it again restores both.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
PANE_HEIGHT = 250
SPHERE = 3
NORMALS_TEXT = "Normals"

try:
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QApplication, QMenu, QSplitter, QToolButton, QWidget

    from guitest import check, finish, plugin_problem, require, run, section, shot, viewer_up, widgets_of

    def visible_one(class_name):
        found = [w for w in widgets_of(class_name) if w.isVisible()]
        return found[0] if found else None

    def overflow_button(bar):
        return bar.findChild(QToolButton, "overflowButton") if bar is not None else None

    def overflow_shown(bar):
        button = overflow_button(bar)
        return button is not None and button.isVisibleTo(bar)

    def overflow_menu(bar):
        return bar.findChild(QMenu, "overflowMenu")

    def vertical_splitter_of(tab):
        child = tab
        sp = tab.parentWidget()
        while sp is not None and not (isinstance(sp, QSplitter) and sp.orientation() == Qt.Vertical):
            child = sp
            sp = sp.parentWidget()
        return sp, child

    def set_pane_height(tab, target):
        for _ in range(4):
            sp, child = vertical_splitter_of(tab)
            if sp is None:
                return False
            sizes = list(sp.sizes())
            i = sp.indexOf(child)
            delta = target - sizes[i]
            if delta == 0:
                break
            j = i + 1 if i + 1 < len(sizes) else i - 1
            sizes[i] += delta
            sizes[j] -= delta
            sp.setSizes(sizes)
            QApplication.processEvents()
        return True

    def normals_action(bar):
        """The action of the bar's Normals button, found through the button so it is the one the bar drives."""
        for button in bar.findChildren(QToolButton):
            action = button.defaultAction()
            if action is not None and action.text() == NORMALS_TEXT:
                return button, action
        return None, None

    def steps():
        sphere = app.createNode("GeoPrimitive")
        require(sphere is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
        sphere.getParam("type").setValue(SPHERE)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        require(viewer.connectInput(0, sphere), "connect the Viewer to the GeoPrimitive")
        ok = yield ("until", lambda: viewer_up() and visible_one("SceneDisplayBar") is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer and its display bar are up")
        yield ("sleep", SETTLE_MS)

        def parts():
            tab = visible_one("ViewerTab")
            return tab, visible_one("SceneDisplayBar"), visible_one("SceneToolBar")

        section("default layout")
        tab, display, tools = parts()
        require(tab is not None and display is not None and tools is not None, "the viewer tab and both bars are shown")
        check(tab.height() > PANE_HEIGHT, "the viewer tab is taller than %d px by default (%d)" % (PANE_HEIGHT, tab.height()))
        check(not overflow_shown(display), "the display bar shows no » button at the default layout")
        check(not overflow_shown(tools), "the tool bar shows no » button at the default layout")
        shot("m871_default.png")

        section("shrunk pane")
        require(set_pane_height(tab, PANE_HEIGHT), "the viewer pane sits in a vertical splitter")
        yield ("sleep", SETTLE_MS)
        tab, display, tools = parts()
        check(tab.height() <= PANE_HEIGHT, "the viewer tab is at most %d px high (%d)" % (PANE_HEIGHT, tab.height()))
        check(overflow_shown(display), "the display bar shows its » button at %d px" % PANE_HEIGHT)
        shot("m871_pane_250.png")

        section("overflow menu shares state")
        button, action = normals_action(display)
        require(action is not None, "the display bar has a Normals button driven by an action")
        menu = overflow_menu(display)
        require(menu is not None, "the display bar has an overflow menu")
        menu.aboutToShow.emit()
        entries = [a for a in menu.actions() if a.text() == NORMALS_TEXT]
        check(len(entries) == 1, "the overflow menu lists Normals once")
        before = action.isChecked()
        if entries:
            check(entries[0] is action or entries[0].isChecked() == before,
                  "the menu entry shows the action's checked state (%r)" % before)
            entries[0].trigger()
        yield ("sleep", SETTLE_MS)
        check(action.isChecked() != before, "triggering Normals from the menu flips the action (now %r)" % action.isChecked())
        check(button.isChecked() == action.isChecked(), "the Normals button follows the action")
        if entries:
            entries[0].trigger()
        yield ("sleep", SETTLE_MS)
        check(action.isChecked() == before and button.isChecked() == before, "triggering it again restores both")
        finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
