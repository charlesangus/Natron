"""GUI check that the viewer's persistent-message banner collapses to one summary line and back.

Graph: Constant -> SlitScan1 -> SlitScan2 -> Merge (input B) -> Viewer, with a Read of a missing
file into the Merge's input A. Both SlitScans span more than 64 frames and post warnings; the Read
posts an error, so the banner is red and lists three messages.

Steps:
  1. by default the banner is expanded: its height covers every wrapped line (at least one row per
     message) and its colour reaches the bottom of that height;
  2. a click on the chevron collapses it to one row, still red, while natronPersistentMessages
     still lists all three messages; the press is followed by a left drag and a middle press and
     release before the left release, none of which may pan;
  3. while collapsed, a probe just below the one-row strip shows the image, not banner colour;
  4. the summary line (natronPersistentMessageLines) is exactly "▸ 2 warnings, 1 error", and the
     collapsed banner is much narrower than the viewer;
  5. while collapsed, disconnecting the Read drops the error from the summary and turns it yellow,
     and reconnecting brings it back, without expanding;
  6. a click on the collapsed line expands it again;
  7. a double click on the chevron toggles once, to collapsed;
  8. on a narrow viewer the summary keeps the counts and the chevron and fits the viewer;
  9. a double click on the collapsed line toggles once, to expanded;
 10. with the Viewer Messages Collapsed preference on, a newly created viewer starts collapsed.
No click moves the image: the viewer's pixels below the expanded banner are compared before and
after each click, after hover moves that would carry on a pan left running.

The chevron sits at the left of the banner's first row, in both states. Its position is not
published, so it is found by hovering along that row from the left until the viewer shows the
pointing-hand cursor it sets over the toggle. The banner's size comes from
natronPersistentMessageRect.

Screenshots: m899_expanded.png, m899_collapsed.png, m899_below_strip.png, m899_reexpanded.png,
m899_new_viewer_collapsed.png (full window) and a _viewer.png crop of each.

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
NB_MESSAGES = 3
BANNER_PROBE_MARGIN_X = 30
YELLOW = (166, 166, 0)
RED = (128, 0, 0)
COLOUR_TOLERANCE = 12
MIN_TEXT_PIXELS = 40
MAX_ROW_HEIGHT = 60
HOVER_STEP_PX = 2
SIGNATURE_STEP_PX = 8
MAX_SIGNATURE_CHANGE = 0.01
CONSTANT_COLOUR = (0.1, 0.3, 0.8, 1.0)
NARROW_WIDTH = 260
DRAG_STEPS = 6
DRAG_STEP_PX = 25
QWIDGETSIZE_MAX = 16777215
CHEVRON_COLLAPSED = "\u25b8 "
CHEVRON_EXPANDED = "\u25be "
MAX_CHEVRON_X = 60
MAX_COLLAPSED_WIDTH_FRACTION = 0.5
FULL_COUNTS = "2 warnings, 1 error"
WARNING_COUNTS = "2 warnings"

try:
    import NatronEngine
    import shiboken6
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    settings = NatronEngine.natron.getSettings()
    collapsed_pref = settings.getParam("viewerMessagesCollapsed")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def pointer(w):
        return shiboken6.getCppPointer(w)[0]

    def viewer_pointers():
        return set(pointer(w) for w in widgets_of("ViewerGL"))

    def viewer_widget(ptr):
        for w in widgets_of("ViewerGL"):
            if pointer(w) == ptr:
                return w
        return None

    def first_visible_viewer():
        visible = [w for w in widgets_of("ViewerGL") if w.isVisible()]
        return pointer(visible[0]) if visible else None

    def grab_viewer(ptr):
        """The viewer's area of a screen grab (a widget grab of the GL viewer can come out blank
        under llvmpipe), as a QImage."""
        w = viewer_widget(ptr)
        if w is None or not w.isVisible():
            return None
        QApplication.processEvents()
        origin = w.mapToGlobal(w.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(origin.x(), origin.y(), w.width(), w.height())

    def rgb(image, x, y):
        c = image.pixelColor(x, y)
        return (c.red(), c.green(), c.blue())

    def near(c, target):
        return c is not None and all(abs(a - b) <= COLOUR_TOLERANCE for a, b in zip(c, target))

    def banner_like(c):
        return near(c, RED) or near(c, YELLOW)

    def messages_of(ptr):
        w = viewer_widget(ptr)
        value = w.property("natronPersistentMessages") if w is not None else None
        return [str(m) for m in value] if value else []

    def banner_height(ptr):
        w = viewer_widget(ptr)
        rect = w.property("natronPersistentMessageRect") if w is not None else None
        if rect is None or rect.isEmpty():
            return 0
        return rect.height()

    def banner_width(ptr):
        w = viewer_widget(ptr)
        rect = w.property("natronPersistentMessageRect") if w is not None else None
        if rect is None or rect.isEmpty():
            return 0
        return rect.width()

    def colour_at(ptr, y, x=None):
        """The colour at row y, by default inside the banner: near its right edge, which is the
        viewer's right edge when expanded."""
        image = grab_viewer(ptr)
        if image is None or y < 0 or y >= image.height():
            return None
        if x is None:
            bw = banner_width(ptr)
            x = (min(bw, image.width()) if bw > 0 else image.width()) - BANNER_PROBE_MARGIN_X
        return rgb(image, x, y)

    def light_text_pixels(ptr, rows):
        image = grab_viewer(ptr)
        if image is None:
            return 0
        count = 0
        for y in range(2, min(rows, image.height())):
            for x in range(0, min(image.width() // 2, max(banner_width(ptr), 1))):
                c = image.pixelColor(x, y)
                if (c.red() + c.green() + c.blue()) / 3.0 > 170:
                    count += 1
        return count

    def signature(ptr, top):
        """Samples of the viewer's pixels from row top down, to tell whether the image moved."""
        image = grab_viewer(ptr)
        if image is None:
            return []
        return [rgb(image, x, y)
                for y in range(top, image.height(), SIGNATURE_STEP_PX)
                for x in range(0, image.width(), SIGNATURE_STEP_PX)]

    def signature_change(a, b):
        if not a or len(a) != len(b):
            return 1.0
        changed = sum(1 for p, q in zip(a, b) if not near(p, q))
        return changed / float(len(a))

    def mouse(w, kind, pos, button, buttons):
        QApplication.sendEvent(w, QMouseEvent(kind, QPointF(pos), QPointF(w.mapToGlobal(pos)), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def hover(w, pos):
        mouse(w, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)

    def click(ptr, pos):
        w = viewer_widget(ptr)
        require(w is not None, "the viewer widget is still there to click")
        hover(w, pos)
        mouse(w, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(w, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)

    def hover_away(w):
        """Plain moves over the image: a pan or zoom left running by a swallowed release would
        move the image on these."""
        for i in range(DRAG_STEPS):
            hover(w, QPoint(w.width() // 2 + i * DRAG_STEP_PX // 2, w.height() - 20 - i * DRAG_STEP_PX // 2))

    def click_and_drag(ptr, pos):
        """A left press on pos, a left drag away from it, a middle press, drag and release while
        the left is still held, then the left release."""
        w = viewer_widget(ptr)
        require(w is not None, "the viewer widget is still there to click")
        hover(w, pos)
        mouse(w, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        last = pos
        for i in range(1, DRAG_STEPS + 1):
            last = QPoint(pos.x() - i * DRAG_STEP_PX, pos.y() + i * DRAG_STEP_PX)
            mouse(w, QEvent.MouseMove, last, Qt.NoButton, Qt.LeftButton)
        both = Qt.LeftButton | Qt.MiddleButton
        mouse(w, QEvent.MouseButtonPress, last, Qt.MiddleButton, both)
        for i in range(1, DRAG_STEPS + 1):
            mouse(w, QEvent.MouseMove, QPoint(last.x() + i * DRAG_STEP_PX, last.y() + i * DRAG_STEP_PX // 2), Qt.NoButton, both)
        mouse(w, QEvent.MouseButtonRelease, last, Qt.MiddleButton, Qt.LeftButton)
        mouse(w, QEvent.MouseButtonRelease, last, Qt.LeftButton, Qt.NoButton)
        hover_away(w)

    def double_click(ptr, pos):
        """The sequence Qt delivers for a double click: press, release, double click, release."""
        w = viewer_widget(ptr)
        require(w is not None, "the viewer widget is still there to double-click")
        hover(w, pos)
        mouse(w, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(w, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        mouse(w, QEvent.MouseButtonDblClick, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(w, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        hover_away(w)

    def lines_of(ptr):
        w = viewer_widget(ptr)
        value = w.property("natronPersistentMessageLines") if w is not None else None
        return [str(m) for m in value] if value else []

    def summary_of(ptr):
        lines = lines_of(ptr)
        return lines[0] if len(lines) == 1 else None

    def is_summary(line, counts):
        return line == CHEVRON_COLLAPSED + counts

    def over_toggle(w):
        return w.cursor().shape() == Qt.PointingHandCursor

    def find_chevron(ptr, row_y):
        """The centre of the run of first-row positions where the viewer shows the toggle's cursor,
        scanning from the left, or None."""
        w = viewer_widget(ptr)
        if w is None:
            return None
        hits = []
        for x in range(1, w.width() - 1, HOVER_STEP_PX):
            hover(w, QPoint(x, row_y))
            if over_toggle(w):
                hits.append(x)
            elif hits:
                break
        hover(w, QPoint(w.width() // 2, w.height() - 10))
        if not hits:
            return None
        return QPoint((hits[0] + hits[-1]) // 2, row_y)

    def save(ptr, name):
        shot(name + ".png")
        image = grab_viewer(ptr)
        if image is not None:
            path = os.path.join(OUT, name + "_viewer.png")
            report(("SHOT " if image.save(path) else "NOTE could not save ") + path)

    def steps():
        ok = yield ("until", lambda: bool(widgets_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        require(collapsed_pref is not None, "Preferences have a viewerMessagesCollapsed parameter")
        check(not collapsed_pref.getValue(), "the Viewer Messages Collapsed preference defaults to off")
        collapsed_pref.setValue(False)
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        check(ok, "the main window is active")

        section("setup")
        constant = make("Constant", 0, 0)
        colour = constant.getParam("color")
        if colour is not None:
            colour.set(*CONSTANT_COLOUR)
        scan1 = make("SlitScan", 0, 100)
        scan2 = make("SlitScan", 0, 200)
        merge = make("Merge", 0, 300)
        read = make("Read", 200, 200)
        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(0, 400)
        require(scan1.connectInput(0, constant), "connect SlitScan1 to the Constant")
        require(scan2.connectInput(0, scan1), "connect SlitScan2 to SlitScan1")
        require(merge.connectInput(0, scan2), "connect the Merge's B input to SlitScan2")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, merge), "the Viewer shows the Merge")
        require(read.getParam("filename") is not None, "Read has a filename")
        read.getParam("filename").setValue(os.path.join(OUT, "m899_missing_file.exr"))
        app.clearSelection()
        ok = yield ("until", viewer_up, POLL_TIMEOUT_S)
        require(ok, "the viewer is visible")
        ptr = first_visible_viewer()
        require(ptr is not None, "found the visible viewer widget")
        scan1.getParam("retimeGain").setValue(100.0)
        scan2.getParam("retimeGain").setValue(100.0)
        scan2.getParam("retimeOffset").setValue(5.0)
        require(merge.connectInput(1, read), "connect the missing-file Read to the Merge's A input")
        w = viewer_widget(ptr)
        w.setFocus()

        section("default expanded")
        ok = yield ("until", lambda: len(messages_of(ptr)) >= NB_MESSAGES and banner_height(ptr) > 0 and near(colour_at(ptr, 4), RED), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        expanded_h = banner_height(ptr)
        report("NOTE expanded: messages %r, banner height %d, colour %r" % (messages_of(ptr), expanded_h, colour_at(ptr, 4)))
        require(ok, "the banner shows %d messages in red within %gs" % (NB_MESSAGES, POLL_TIMEOUT_S))
        check(near(colour_at(ptr, expanded_h - 3), RED), "expanded: the banner colour reaches its last row (y %d: %r)" % (expanded_h - 3, colour_at(ptr, expanded_h - 3)))
        expanded_w = banner_width(ptr)
        check(expanded_w == viewer_widget(ptr).width(), "expanded: the banner spans the viewer (%d px vs %d px)" % (expanded_w, viewer_widget(ptr).width()))
        check(lines_of(ptr)[:1] and lines_of(ptr)[0].startswith(CHEVRON_EXPANDED), "expanded: the first line starts with the chevron (%r)" % (lines_of(ptr)[:1],))
        check(not banner_like(colour_at(ptr, expanded_h + 4)), "expanded: below the banner is not banner colour (%r)" % (colour_at(ptr, expanded_h + 4),))
        save(ptr, "m899_expanded")

        section("collapse")
        chevron = find_chevron(ptr, 6)
        report("NOTE chevron found at %r" % (chevron,))
        require(chevron is not None, "hovering along the first row finds the toggle (pointing-hand cursor)")
        check(chevron.x() <= MAX_CHEVRON_X, "the chevron is at the left of the first row (x %d)" % chevron.x())
        yield ("sleep", SETTLE_MS)
        before = signature(ptr, expanded_h + 2)
        click_and_drag(ptr, chevron)
        ok = yield ("until", lambda: 0 < banner_height(ptr) < expanded_h, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        collapsed_h = banner_height(ptr)
        messages = messages_of(ptr)
        report("NOTE collapsed: banner height %d (expanded %d), messages %r" % (collapsed_h, expanded_h, messages))
        check(ok, "a click on the chevron shrinks the banner")
        check(0 < collapsed_h <= MAX_ROW_HEIGHT, "collapsed: the banner is one row high (%d px)" % collapsed_h)
        check(expanded_h >= NB_MESSAGES * collapsed_h - NB_MESSAGES, "expanded: the banner held at least one row per message (%d px vs %d px per row)" % (expanded_h, collapsed_h))
        check(near(colour_at(ptr, collapsed_h // 2), RED), "collapsed: the strip is red (%r)" % (colour_at(ptr, collapsed_h // 2),))
        collapsed_w = banner_width(ptr)
        viewer_w = viewer_widget(ptr).width()
        check(0 < collapsed_w <= viewer_w * MAX_COLLAPSED_WIDTH_FRACTION, "collapsed: the banner is much narrower than the viewer (%d px vs %d px)" % (collapsed_w, viewer_w))
        right = colour_at(ptr, collapsed_h // 2, viewer_w - BANNER_PROBE_MARGIN_X)
        check(not banner_like(right), "collapsed: the viewer's right side shows the image, not banner colour (%r)" % (right,))
        text = light_text_pixels(ptr, collapsed_h)
        check(text >= MIN_TEXT_PIXELS, "collapsed: the summary line has light text on it (%d text pixels)" % text)
        check(len(messages) == NB_MESSAGES, "collapsed: natronPersistentMessages still lists %d messages (got %d)" % (NB_MESSAGES, len(messages)))
        change = signature_change(before, signature(ptr, expanded_h + 2))
        check(change <= MAX_SIGNATURE_CHANGE, "the chevron click, with a left drag and a middle press during it, leaves the image where it was (%.1f%% of samples changed)" % (100 * change))
        save(ptr, "m899_collapsed")

        section("below the strip")
        probe = colour_at(ptr, collapsed_h + 4)
        report("NOTE collapsed: below the strip %r, below the expanded height %r" % (probe, colour_at(ptr, expanded_h + 4)))
        check(probe is not None and not banner_like(probe), "collapsed: just below the strip shows the image, not banner colour (%r)" % (probe,))
        middle = (collapsed_h + expanded_h) // 2
        check(not banner_like(colour_at(ptr, middle)), "collapsed: where the expanded banner was shows the image (y %d: %r)" % (middle, colour_at(ptr, middle)))
        save(ptr, "m899_below_strip")

        section("summary text")
        summary = summary_of(ptr)
        report("NOTE collapsed lines: %r" % (lines_of(ptr),))
        check(is_summary(summary, FULL_COUNTS), "collapsed: one line reading exactly '%s%s' (%r)" % (CHEVRON_COLLAPSED, FULL_COUNTS, summary))

        section("messages change while collapsed")
        require(merge.disconnectInput(1) is not False, "disconnect the Read from the Merge")
        ok = yield ("until", lambda: len(messages_of(ptr)) == NB_MESSAGES - 1 and is_summary(summary_of(ptr), WARNING_COUNTS), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        report("NOTE without the Read: lines %r, banner height %d, colour %r" % (lines_of(ptr), banner_height(ptr), colour_at(ptr, collapsed_h // 2)))
        check(ok, "collapsed: dropping the error leaves a '%s' summary (%r)" % (WARNING_COUNTS, summary_of(ptr)))
        check(banner_height(ptr) == collapsed_h, "collapsed: the banner stays one row when a message goes (%d px)" % banner_height(ptr))
        check(near(colour_at(ptr, collapsed_h // 2), YELLOW), "collapsed: warnings only, the strip is yellow (%r)" % (colour_at(ptr, collapsed_h // 2),))
        require(merge.connectInput(1, read), "reconnect the Read to the Merge")
        ok = yield ("until", lambda: len(messages_of(ptr)) == NB_MESSAGES and is_summary(summary_of(ptr), FULL_COUNTS), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        check(ok, "collapsed: a new error comes back into the summary (%r)" % (summary_of(ptr),))
        check(banner_height(ptr) == collapsed_h, "collapsed: a new message does not expand the banner (%d px)" % banner_height(ptr))
        check(near(colour_at(ptr, collapsed_h // 2), RED), "collapsed: with the error back, the strip is red (%r)" % (colour_at(ptr, collapsed_h // 2),))

        section("expand")
        w = viewer_widget(ptr)
        before = signature(ptr, expanded_h + 2)
        click(ptr, QPoint(banner_width(ptr) // 2, collapsed_h // 2))
        hover_away(w)
        ok = yield ("until", lambda: banner_height(ptr) >= expanded_h, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        report("NOTE re-expanded: banner height %d" % banner_height(ptr))
        check(ok, "a click on the collapsed line expands the banner")
        check(banner_height(ptr) == expanded_h, "re-expanded: the banner is as tall as before (%d px vs %d px)" % (banner_height(ptr), expanded_h))
        check(near(colour_at(ptr, expanded_h - 3), RED), "re-expanded: the banner colour reaches its last row (%r)" % (colour_at(ptr, expanded_h - 3),))
        check(len(messages_of(ptr)) == NB_MESSAGES, "re-expanded: natronPersistentMessages lists %d messages" % NB_MESSAGES)
        change = signature_change(before, signature(ptr, expanded_h + 2))
        check(change <= MAX_SIGNATURE_CHANGE, "the collapsed-line click leaves the image where it was (%.1f%% of samples changed)" % (100 * change))
        save(ptr, "m899_reexpanded")

        section("double click on the chevron")
        before = signature(ptr, expanded_h + 2)
        double_click(ptr, chevron)
        yield ("sleep", SETTLE_MS)
        report("NOTE after a double click on the chevron: banner height %d" % banner_height(ptr))
        check(banner_height(ptr) == collapsed_h, "a double click on the chevron toggles once, to collapsed (%d px)" % banner_height(ptr))
        change = signature_change(before, signature(ptr, expanded_h + 2))
        check(change <= MAX_SIGNATURE_CHANGE, "the double click leaves the image where it was (%.1f%% of samples changed)" % (100 * change))

        section("narrow viewer")
        w = viewer_widget(ptr)
        try:
            w.setMaximumWidth(NARROW_WIDTH)
            ok = yield ("until", lambda: w.width() <= NARROW_WIDTH and 0 < banner_width(ptr) <= w.width(), POLL_TIMEOUT_S)
            yield ("sleep", SETTLE_MS)
            summary = summary_of(ptr)
            report("NOTE narrow (%d px): lines %r" % (w.width(), lines_of(ptr)))
            check(ok, "narrowing the viewer keeps the banner inside it (%d px of %d px)" % (banner_width(ptr), w.width()))
            check(is_summary(summary, FULL_COUNTS), "narrow: the summary keeps the counts and the chevron (%r)" % (summary,))
            check(0 < banner_height(ptr) <= MAX_ROW_HEIGHT, "narrow: the banner is still one row (%d px)" % banner_height(ptr))
            save(ptr, "m899_narrow")
        finally:
            w.setMaximumWidth(QWIDGETSIZE_MAX)
        ok = yield ("until", lambda: w.width() > NARROW_WIDTH and is_summary(summary_of(ptr), FULL_COUNTS) and banner_width(ptr) == collapsed_w, POLL_TIMEOUT_S)
        check(ok, "widening the viewer again restores the collapsed banner width (%d px vs %d px)" % (banner_width(ptr), collapsed_w))

        section("double click on the collapsed line")
        yield ("sleep", SETTLE_MS)
        before = signature(ptr, expanded_h + 2)
        double_click(ptr, QPoint(BANNER_PROBE_MARGIN_X, collapsed_h // 2))
        yield ("sleep", SETTLE_MS)
        report("NOTE after a double click on the collapsed line: banner height %d" % banner_height(ptr))
        check(banner_height(ptr) == expanded_h, "a double click on the collapsed line toggles once, to expanded (%d px vs %d px)" % (banner_height(ptr), expanded_h))
        change = signature_change(before, signature(ptr, expanded_h + 2))
        check(change <= MAX_SIGNATURE_CHANGE, "the double click leaves the image where it was (%.1f%% of samples changed)" % (100 * change))

        section("preference: new viewer starts collapsed")
        try:
            collapsed_pref.setValue(True)
            existing = viewer_pointers()
            viewer2 = app.createNode("Viewer")
            require(viewer2 is not None, "create a second Viewer")
            viewer2.setPosition(200, 400)
            require(viewer2.connectInput(0, merge), "the second Viewer shows the Merge")
            ok = yield ("until", lambda: bool(viewer_pointers() - existing), POLL_TIMEOUT_S)
            require(ok, "the second Viewer has a viewer widget")
            ptr2 = list(viewer_pointers() - existing)[0]
            ok = yield ("until", lambda: viewer_widget(ptr2) is not None and viewer_widget(ptr2).isVisible(), POLL_TIMEOUT_S)
            check(ok, "the second viewer is visible")
            ok = yield ("until", lambda: len(messages_of(ptr2)) >= NB_MESSAGES and banner_height(ptr2) > 0 and near(colour_at(ptr2, 4), RED), POLL_TIMEOUT_S)
            yield ("sleep", SETTLE_MS)
            new_h = banner_height(ptr2)
            report("NOTE new viewer: banner height %d, messages %r" % (new_h, messages_of(ptr2)))
            check(ok, "the second viewer shows the %d messages in red" % NB_MESSAGES)
            check(0 < new_h <= MAX_ROW_HEIGHT and new_h < expanded_h, "the second viewer starts collapsed to one row (%d px)" % new_h)
            check(not banner_like(colour_at(ptr2, new_h + 4)), "the second viewer shows the image below its strip (%r)" % (colour_at(ptr2, new_h + 4),))
            save(ptr2, "m899_new_viewer_collapsed")
        finally:
            collapsed_pref.setValue(False)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
