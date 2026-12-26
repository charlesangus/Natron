"""The 3D viewer's bars fold what does not fit behind a "»" button and its rows clip, so the viewer pane can shrink.

Graph: a GeoPrimitive into the Viewer, so the display bar's marker toggles are enabled. The script checks:
  - at the default layout the viewer tab is taller than PANE_HEIGHT, wider than PANE_WIDTH, the side bars and the
    player row show no "»" button, and the first and second rows keep their leading controls (DEFAULT_KEPT) on
    the bar: a row wider than the pane may fold only its trailing entries (screenshot m871_default);
  - with the viewer pane set to PANE_HEIGHT px high through its vertical splitter, the viewer tab is at most
    that high, the display bar shows "»", the overflow menu lists the Normals toggle among its entries, and
    every folded entry of either bar has a short plain-text label, not a rich-text tooltip
    (screenshot m871_pane_250);
  - triggering Normals from the overflow menu changes the checked state of the very action the bar's Normals
    button is driven by, and the button follows; triggering it again restores both;
  - with the viewer pane set to PANE_WIDTH px wide through its horizontal splitter, the viewer tab is at most
    that wide, and each of its horizontal rows (VIEWER_ROWS) shows its "»" button with short plain-text labels on
    its folded entries (screenshot m871_pane_300w);
  - with the viewer pane set to MIN_PANE_HEIGHT px high, the viewer tab is at most that high.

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
PANE_WIDTH = 300
MIN_PANE_HEIGHT = 120
MAX_ENTRY_TEXT = 40
SPHERE = 3
NORMALS_TEXT = "Normals"
VIEWER_ROWS = ("viewerFirstRow", "viewerSecondRow", "viewerPlayerRow")
# The overflow-menu labels of the controls each row shows in full at the default layout. The rows are wider than
# the default viewer pane in the gate's window, so their trailing entries may fold there, but never these.
DEFAULT_KEPT = {
    "viewerFirstRow": ("Display Channels", "Layer", "Alpha Channel", "Zoom", "Proxy Mode", "Proxy Level",
                       "Auto Proxy", "Input A"),
    "viewerSecondRow": ("Neutral Gain", "Gain", "Neutral Gamma", "Gamma", "Display", "View"),
}

try:
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QApplication, QMenu, QSplitter, QToolButton, QWidget

    from guitest import check, finish, plugin_problem, require, run, section, shot, widgets_of

    def visible_one(key):
        """A visible widget of a class, or of the object name after "#" for classes without a meta-object of their own."""
        if key.startswith("#"):
            found = [w for w in QApplication.allWidgets() if w.objectName() == key[1:] and w.isVisible()]
        else:
            found = [w for w in widgets_of(key) if w.isVisible()]
        return found[0] if found else None

    def overflow_button(bar):
        return bar.findChild(QToolButton, "overflowButton") if bar is not None else None

    def overflow_shown(bar):
        button = overflow_button(bar)
        return button is not None and button.isVisibleTo(bar)

    def overflow_menu(bar):
        return bar.findChild(QMenu, "overflowMenu")

    def check_plain_entries(name, bar):
        bar_menu = overflow_menu(bar)
        check(bar_menu is not None, "the %s bar has an overflow menu" % name)
        if bar_menu is None:
            return
        bar_menu.aboutToShow.emit()
        texts = [a.text() for a in bar_menu.actions() if not a.isSeparator()]
        check(bool(texts), "the %s bar's overflow menu lists entries" % name)
        raw = [t for t in texts if not t or "<" in t or len(t) > MAX_ENTRY_TEXT]
        check(not raw, "the %s bar's overflow entries have short plain labels (%s)" % (name, " | ".join(raw)))

    def splitter_of(tab, orientation):
        child = tab
        sp = tab.parentWidget()
        while sp is not None and not (isinstance(sp, QSplitter) and sp.orientation() == orientation):
            child = sp
            sp = sp.parentWidget()
        return sp, child

    def set_pane_height(tab, target):
        return set_pane_size(tab, Qt.Vertical, target)

    def set_pane_width(tab, target):
        return set_pane_size(tab, Qt.Horizontal, target)

    def set_pane_size(tab, orientation, target):
        for _ in range(4):
            sp, child = splitter_of(tab, orientation)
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
        ok = yield ("until", lambda: visible_one("ViewerTab") is not None and visible_one("#sceneDisplayBar") is not None,
                     STARTUP_TIMEOUT_S)
        require(ok, "the viewer and its display bar are up")
        yield ("sleep", SETTLE_MS)

        def parts():
            tab = visible_one("ViewerTab")
            return tab, visible_one("#sceneDisplayBar"), visible_one("#sceneToolBar")

        section("default layout")
        tab, display, tools = parts()
        require(tab is not None and display is not None and tools is not None, "the viewer tab and both bars are shown")
        check(tab.height() > PANE_HEIGHT, "the viewer tab is taller than %d px by default (%d)" % (PANE_HEIGHT, tab.height()))
        check(tab.width() > PANE_WIDTH, "the viewer tab is wider than %d px by default (%d)" % (PANE_WIDTH, tab.width()))
        check(not overflow_shown(display), "the display bar shows no » button at the default layout")
        check(not overflow_shown(tools), "the tool bar shows no » button at the default layout")
        shown = [b.parentWidget().objectName() or b.parentWidget().metaObject().className()
                 for b in tab.findChildren(QToolButton, "overflowButton") if b.isVisibleTo(tab)]
        shown = [name for name in shown if name not in DEFAULT_KEPT]
        check(not shown, "no » button shows in the viewer at the default layout outside the first and second rows (%s)"
              % ", ".join(shown))
        for name, kept in sorted(DEFAULT_KEPT.items()):
            rows = [w for w in tab.findChildren(QWidget) if w.objectName() == name and w.isVisible()]
            check(len(rows) == 1, "the viewer shows its %s bar at the default layout" % name)
            if len(rows) != 1:
                continue
            folded = []
            row_menu = overflow_menu(rows[0])
            if row_menu is not None and overflow_shown(rows[0]):
                row_menu.aboutToShow.emit()
                folded = [a.text() for a in row_menu.actions() if not a.isSeparator()]
            folded_text = ", ".join(folded) if folded else "nothing"
            lost = [label for label in kept if label in folded]
            check(not lost, "the %s bar keeps its leading controls at the default layout (lost %s; folded %s)"
                  % (name, ", ".join(lost) or "none", folded_text))
        shot("m871_default.png")

        section("shrunk pane")
        require(set_pane_height(tab, PANE_HEIGHT), "the viewer pane sits in a vertical splitter")
        yield ("sleep", SETTLE_MS)
        tab, display, tools = parts()
        check(tab.height() <= PANE_HEIGHT, "the viewer tab is at most %d px high (%d)" % (PANE_HEIGHT, tab.height()))
        check(overflow_shown(display), "the display bar shows its » button at %d px" % PANE_HEIGHT)
        for name, bar in (("display", display), ("tool", tools)):
            bar_menu = overflow_menu(bar)
            if bar_menu is None or not overflow_shown(bar):
                continue
            bar_menu.aboutToShow.emit()
            texts = [a.text() for a in bar_menu.actions() if not a.isSeparator()]
            check(bool(texts), "the %s bar's overflow menu lists entries" % name)
            raw = [t for t in texts if "<" in t or len(t) > MAX_ENTRY_TEXT]
            check(not raw, "the %s bar's overflow entries have short plain labels (%s)" % (name, " | ".join(raw)))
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

        section("narrow pane")
        tab = visible_one("ViewerTab")
        require(tab is not None, "the viewer tab is shown")
        require(set_pane_width(tab, PANE_WIDTH), "the viewer pane sits in a horizontal splitter")
        yield ("sleep", SETTLE_MS)
        tab = visible_one("ViewerTab")
        require(tab is not None, "the viewer tab is still shown")
        check(tab.width() <= PANE_WIDTH, "the viewer tab is at most %d px wide (%d)" % (PANE_WIDTH, tab.width()))
        for name in VIEWER_ROWS:
            rows = [w for w in tab.findChildren(QWidget) if w.objectName() == name and w.isVisible()]
            check(bool(rows), "the viewer shows its %s bar" % name)
            if not rows:
                continue
            check(overflow_shown(rows[0]), "the %s bar shows its \u00bb button at %d px wide" % (name, PANE_WIDTH))
            if overflow_shown(rows[0]):
                check_plain_entries(name, rows[0])
        shot("m871_pane_300w.png")

        section("short pane")
        require(set_pane_height(tab, MIN_PANE_HEIGHT), "the viewer pane sits in a vertical splitter")
        yield ("sleep", SETTLE_MS)
        tab = visible_one("ViewerTab")
        require(tab is not None, "the viewer tab is still shown")
        check(tab.height() <= MIN_PANE_HEIGHT, "the viewer tab is at most %d px high (%d)" % (MIN_PANE_HEIGHT, tab.height()))
        finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
