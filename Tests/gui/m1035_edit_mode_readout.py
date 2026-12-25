"""Evidence for the Edit Mode readout box, the ruler and the gear feedback, in the real application.

Run with:
    docker exec natron-dev bash -c 'cd <tree> && \
        NATRON_GUI_TEST_OUT=build/m1035-shots GUI_TEST_TIMEOUT=1200 \
        Tests/gui/run-gui-test.sh Tests/gui/m1035_edit_mode_readout.py <Natron binary or AppImage>'

Sections, each with numbers and captioned screenshots (a NOTE "caption" line precedes each SHOT):
- graphics: in Crosshair + reveal, a press on Blur size, the Transform group's scale and rotate
  and the Transform's transformAmount shows the ruler; the Transform group's translate (the pad)
  and Grade gain show a disc with the gear arc under it. Each one's readout box shows the knob's
  value, and the ruler's needle value is the knob's value.
- gears: mid-stroke, with no modifier, Ctrl, Shift and Ctrl+Shift, the ruler's gear bar or the
  disc's gear arc lights x1, x0.1, x4 and x0.01, one screenshot per gear per graphic.
- rotate: with editModeRotateClockwise on, 40 px right turns the Transform's rotate by -10
  degrees, the tape's values fall to the right and the right pill reads "Clockwise"; with it off,
  the same drag gives +10, the tape's values rise to the right and the right pill reads
  "Counter-clockwise".
- hints: for each editModeHintDisplay level, the ruler (Blur size) and the disc (Grade gain):
  Basic and Advanced show the pills and the gear captions, Expert hides both but keeps the
  segments.
- widget-cursor: the Widget cursor graphic is the compact ruler on Blur size, with the readout
  under it and no pills, and the disc with its gear arc on Grade gain.
- crosshair-only: no graphic comes up; the pointer's hint block carries the value line, read at
  the press, mid-stroke, after the release and after Ctrl+Z, and still there at Expert.
- int: FrameHold's increment shows the ruler; its readout and every ruler label are whole
  numbers before, during and after a stroke.

In every stroke the readout is read at the press, after each gear move, after the release (from
the pointer's hint block, which takes over once the graphic goes) and after Ctrl+Z. A bare Ctrl
press with no pointer move relights the gear and redraws the graphic. The ruler, the readout box
and the pills render nothing at their unpainted corners, so no theme background shows there.

Knob widgets carry no object name; KnobGui puts the knob's script name in bold at the start of its
tooltip, so that is how a knob's widgets are found. Every stroke is undone with one Ctrl+Z.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 1150
SETTLE_MS = 400
PANEL_MS = 900
STROKE_MS = 150
# The X server delivers the move from QCursor.setPos() asynchronously. Arriving after a
# synthetic press, that buttonless real move reads as a release Edit Mode never saw, which
# ends the stroke before it starts.
POINTER_SETTLE_MS = 300
GEAR_STEP_PX = 6

BLUR_ID = "Blur"
TRANSFORM_ID = "Transform"
GRADE_ID = "Grade"
FRAMEHOLD_ID = "FrameHold"
GAIN = "gain"

FEEDBACK_CROSSHAIR = 0
FEEDBACK_WIDGET = 1
FEEDBACK_CROSSHAIR_ONLY = 2
HINT_LEVELS = ((0, "basic"), (1, "advanced"), (2, "expert"))

TIMES = u"×"
GEARS = (
    ("x1", "none", None),
    ("x0.1", "ctrl", "ControlModifier"),
    ("x4", "shift", "ShiftModifier"),
    ("x0.01", "ctrl-shift", "ControlShift"),
)
CLOCKWISE = u"Clockwise ↻"
COUNTER_CLOCKWISE = u"Counter-clockwise ↺"

try:
    import faulthandler
    import gc

    import NatronEngine
    import shiboken6
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, QRect, Qt
    from PySide6.QtGui import QCursor, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QMainWindow, QScrollArea, QWidget

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def dpi_scale():
        return QGuiApplication.primaryScreen().logicalDotsPerInchX() / 96.0

    def ptr(obj):
        return shiboken6.getCppPointer(obj)[0]

    def is_inside(widget, ancestor):
        if widget is None or ancestor is None:
            return False
        target = ptr(ancestor)
        w = widget
        while w is not None:
            if ptr(w) == target:
                return True
            w = w.parentWidget()
        return False

    def global_rect(w):
        return QRect(w.mapToGlobal(QPoint(0, 0)), w.size())

    def fmt_rect(r):
        return "(%d,%d %dx%d)" % (r.x(), r.y(), r.width(), r.height())

    def screen_rect():
        return QGuiApplication.primaryScreen().geometry()

    def gear_mods(name):
        if name is None:
            return Qt.NoModifier
        if name == "ControlShift":
            return Qt.ControlModifier | Qt.ShiftModifier
        return getattr(Qt, name)

    def gear_caption(label):
        return TIMES + label[1:]

    # ---- application widgets -------------------------------------------------------------------

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def named(name, visible_only=False):
        found = []
        for w in QApplication.allWidgets():
            try:
                if w.objectName() != name:
                    continue
                if visible_only and not w.isVisible():
                    continue
                found.append(w)
            except RuntimeError:
                continue
        return found

    def first_named(name, visible_only=False):
        found = named(name, visible_only)
        return found[0] if found else None

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QWidget):
                    if gt.class_name(w) == "LineEdit" and w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def raise_panel(node):
        """Opens node's panel, or brings it to the top of the properties bin if it is open."""
        view = node_graph_view()
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        QApplication.processEvents()

    def live_children(root):
        out = []
        try:
            kids = root.findChildren(QWidget)
        except RuntimeError:
            return out
        for w in kids:
            try:
                w.objectName()
                out.append(w)
            except RuntimeError:
                continue
        return out

    def tagged(w, name):
        try:
            return ("<b>%s</b>" % name) in (w.toolTip() or "")[:200]
        except RuntimeError:
            return False

    def knob_widget(panel, name):
        """A visible, non-label widget of the knob, scrolled into view."""
        for w in live_children(panel):
            if not tagged(w, name) or isinstance(w, QLabel) or w.width() < 4 or w.height() < 4:
                continue
            a = w.parentWidget()
            while a is not None:
                if isinstance(a, QScrollArea):
                    a.ensureWidgetVisible(w)
                    break
                a = a.parentWidget()
            QApplication.processEvents()
            if w.isVisible() and not w.visibleRegion().isEmpty():
                return w
        return None

    def widget_centre(w):
        return w.mapToGlobal(w.rect().center())

    def hover_knob(panel, name):
        """Moves the real pointer over the knob; true when the widget under it is in the panel."""
        w = knob_widget(panel, name)
        if w is None:
            return False
        g = widget_centre(w)
        QCursor.setPos(g)
        QApplication.processEvents()
        return is_inside(QApplication.widgetAt(g), panel)

    def set_pref(name, value):
        NatronEngine.natron.getSettings().getParam(name).set(value)
        QApplication.processEvents()

    def get_pref(name):
        return NatronEngine.natron.getSettings().getParam(name).get()

    # ---- screenshots -------------------------------------------------------------------------

    def shoot(w, name, caption, pad=30):
        """A cropped screenshot of w, announced by its caption."""
        if w is None or not w.isVisible():
            report("NOTE %s: nothing visible to shoot (%s)" % (name, caption))
            return
        QApplication.processEvents()
        r = global_rect(w)
        r = QRect(r.x() - pad, r.y() - pad, r.width() + 2 * pad, r.height() + 2 * pad).intersected(screen_rect())
        pix = QGuiApplication.primaryScreen().grabWindow(0, r.x(), r.y(), r.width(), r.height())
        path = os.path.join(gt.OUT, name + ".png")
        report("NOTE caption %s: %s" % (name, caption))
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def drop_stale_wrappers():
        """Collects Python wrappers nothing refers to any more.

        Shiboken maps C++ addresses to wrappers; a wrapper that outlives its widget can be handed
        back for a new widget at the same address, already marked deleted."""
        gc.collect()

    # ---- input -------------------------------------------------------------------------------

    def gmouse(kind, g, button, buttons, mods=Qt.NoModifier):
        w = main_window()
        local = QPointF(w.mapFromGlobal(g))
        QApplication.sendEvent(w, QMouseEvent(kind, local, QPointF(w.mapToGlobal(local)), button, buttons, mods))
        QApplication.processEvents()

    def send_key(key, mods=Qt.NoModifier, target=None):
        target = target or main_window()
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, key, mods))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, key, mods))
        QApplication.processEvents()

    def shortcut_action():
        for a in main_window().actions():
            if a.shortcut().toString() == "Ctrl+E" or "Hovered or Last-Touched" in a.text():
                return a
        return None

    def engaged():
        return QApplication.overrideCursor() is not None

    def ctrl_e(via_shortcut=True):
        """Ctrl+E through the window's shortcut map; falls back to the action itself."""
        win = main_window()
        win.activateWindow()
        QApplication.processEvents()
        if via_shortcut:
            QTest.keyClick(win, Qt.Key_E, Qt.ControlModifier)
            QApplication.processEvents()
            return
        a = shortcut_action()
        if a is not None:
            a.trigger()
        QApplication.processEvents()

    def engage_with_ctrl_e():
        ctrl_e(True)
        if not engaged():
            ctrl_e(False)
            report("NOTE the Ctrl+E shortcut did not engage; the action was triggered instead")
        return engaged()

    def leave():
        if engaged():
            send_key(Qt.Key_Escape)
        QApplication.processEvents()

    # ---- Edit Mode readouts ------------------------------------------------------------------

    def hud_block():
        return first_named("ColorTrackballHudBlock", True)

    def hud_knob():
        w = hud_block()
        return w.property("trackballHudKnob") if w is not None else None

    def reveal_window():
        for w in QApplication.topLevelWidgets():
            try:
                if gt.class_name(w) != "QWidget":
                    continue
                if any(gt.class_name(c) == "ColorWheelWidget" for c in w.children() if isinstance(c, QWidget)):
                    return w
            except RuntimeError:
                continue
        return None

    def reveal_shown():
        r = reveal_window()
        return r is not None and r.isVisible()

    class ChildSnapshot(object):
        """The properties of a reveal child, read while the reveal's wrapper is still referenced:
        PySide marks a child wrapper deleted once its parent's wrapper is collected. image is the
        child's own render, taken at the same time."""

        def __init__(self, values, image):
            self._values = values
            self.image = image

        def property(self, name):
            return self._values.get(name)

    CHILD_PROPERTIES = ("editModeRulerValue", "editModeRulerReversed", "editModeRulerCompact",
                        "editModeGear", "editModeGearCaptions", "editModeRulerLabels", "editModeRulerTape",
                        "trackballHudValue", "trackballPillText")

    def snapshot_of(w):
        return ChildSnapshot(dict((p, w.property(p)) for p in CHILD_PROPERTIES), w.grab().toImage())

    def visible_child(name):
        r = reveal_window()
        if r is None:
            return None
        w = r.findChild(QWidget, name)
        if w is None or not w.isVisible():
            return None
        return snapshot_of(w)

    def pointer_block():
        """The hint block of the window that follows the pointer, when it is up."""
        for w in QApplication.topLevelWidgets():
            try:
                if w.objectName() != "ColorTrackballHudWindow" or not w.isVisible():
                    continue
                b = w.findChild(QWidget, "ColorTrackballHudBlock")
                if b is not None and b.isVisible():
                    return snapshot_of(b)
            except RuntimeError:
                continue
        return None

    def pointer_value_text():
        b = pointer_block()
        return (b.property("trackballHudValue") or "") if b is not None else None

    def alpha_at(image, x, y):
        dpr = image.devicePixelRatio() or 1.0
        px, py = int(x * dpr), int(y * dpr)
        if px < 0 or py < 0 or px >= image.width() or py >= image.height():
            return None
        return (image.pixel(px, py) >> 24) & 255

    def unpainted_points(name, snap):
        """Points the child never paints: the corners outside its rounded shapes, and for the
        ruler the gap between the tape and the gear bar."""
        img = snap.image
        dpr = img.devicePixelRatio() or 1.0
        w, h = int(img.width() / dpr), int(img.height() / dpr)
        if name == "EditModeRulerWidget":
            pts = [(0, 0), (w - 1, 0)]
            tape = snap.property("editModeRulerTape")
            if tape is not None:
                pts.append((w // 2, tape.bottom() + 2))
            return pts
        return [(0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)]

    def check_no_theme_background(tag):
        """The theme's QWidget background, when it is painted, fills the child's own render
        edge to edge; these children leave their unpainted points fully transparent."""
        names = ["ColorTrackballReadoutBox"]
        if ruler() is not None:
            names.append("EditModeRulerWidget")
        for side in ("Right", "Left", "Top", "Bottom"):
            if visible_child("ColorTrackballRevealPill" + side) is not None:
                names.append("ColorTrackballRevealPill" + side)
                break
        for name in names:
            snap = visible_child(name)
            if snap is None:
                check(False, "%s: %s is up to check its background" % (tag, name))
                continue
            alphas = [alpha_at(snap.image, x, y) for x, y in unpainted_points(name, snap)]
            check(all(a == 0 for a in alphas),
                  "%s: %s paints no background where it draws nothing (alpha %r)" % (tag, name, alphas))

    def ruler():
        return visible_child("EditModeRulerWidget")

    def gear_arc():
        return visible_child("EditModeGearArc")

    def disc_lower_half_on_screen():
        """(on-screen pixel, the disc's own render) at a point inside the disc's lower half, where the
        gear arc overlaps it: they match only when nothing is painted over the disc there."""
        r = reveal_window()
        if r is None:
            return None
        disc = None
        for c in r.children():
            if isinstance(c, QWidget) and c.isVisible() and c.width() == c.height():
                if disc is None or c.width() > disc.width():
                    disc = c
        if disc is None:
            return None
        local = QPoint(disc.width() // 2, disc.height() // 2 + int(0.3 * disc.height()))
        own = disc.grab()
        dpr = own.devicePixelRatio() or 1.0
        own_px = own.toImage().pixel(int(local.x() * dpr), int(local.y() * dpr))
        g = disc.mapToGlobal(local)
        screen_px = QGuiApplication.primaryScreen().grabWindow(0, g.x(), g.y(), 1, 1).toImage().pixel(0, 0)
        return screen_px, own_px

    def same_rgb(a, b, tolerance=12):
        return all(abs(((a >> s) & 255) - ((b >> s) & 255)) <= tolerance for s in (16, 8, 0))

    def gear_shown():
        """The lit gear caption of whichever gear graphic is up, and whether captions are drawn."""
        g = ruler() or gear_arc()
        if g is None:
            return None, None
        return g.property("editModeGear"), bool(g.property("editModeGearCaptions"))

    def readout_text():
        w = visible_child("ColorTrackballReadoutBox")
        return (w.property("trackballHudValue") or "") if w is not None else None

    def reveal_pill_texts():
        out = []
        for side in ("Right", "Left", "Top", "Bottom"):
            p = visible_child("ColorTrackballRevealPill" + side)
            out.append((p.property("trackballPillText") or "") if p is not None else "")
        return tuple(out)

    def numbers_in(text):
        return [float(m) for m in re.findall(r"[-+−]?\d+(?:\.\d+)?", (text or "").replace(u"−", "-"))]

    def text_shows(text, values):
        """True when every value appears among the text's numbers, to its displayed precision."""
        nums = numbers_in(text)
        return bool(nums) and all(any(abs(n - v) <= max(0.051, abs(v) * 0.01) for n in nums) for v in values)

    def readout_shows(values):
        return text_shows(readout_text(), values)

    def is_whole_text(text):
        return bool(text) and re.match(r"^[-−]?\d+°?$", text.strip()) is not None

    # ---- knob values ---------------------------------------------------------------------------

    def val(node, name):
        p = node.getParam(name)
        return tuple(round(p.getValue(d), 4) for d in range(p.getNumDimensions()))

    def setv(node, name, *values):
        p = node.getParam(name)
        if p.getNumDimensions() == 1:
            p.setValue(values[0])
        else:
            p.set(*values)
        QApplication.processEvents()

    def fmt(t):
        return "(" + ", ".join("%.4g" % v for v in t) + ")"

    def graph_point():
        """A point on the node graph, off every settings panel."""
        return widget_centre(node_graph_view())

    def title_of(node, knob_name):
        return "%s: %s" % (node.getScriptName(), knob_name)

    def engage_on(node, knob_name, colour=False):
        """Hovers the knob in the node's panel, engages with Ctrl+E and checks the HUD title."""
        raise_panel(node)
        panel = panel_of(node)
        if panel is None or not hover_knob(panel, knob_name):
            report("NOTE could not hover %s.%s" % (node.getLabel(), knob_name))
            return False
        engage_with_ctrl_e()
        title = hud_knob()
        if colour:
            return check(engaged() and bool(title) and ": " not in title,
                         "Ctrl+E over %s.%s engages it (HUD title %r)" % (node.getLabel(), knob_name, title))
        expect = title_of(node, knob_name)
        return check(engaged() and title == expect,
                     "Ctrl+E over %s.%s engages it (HUD title %r, expected %r)" % (node.getLabel(), knob_name, title, expect))

    def press():
        start = graph_point()
        QCursor.setPos(start)
        yield ("sleep", POINTER_SETTLE_MS)
        gmouse(QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        yield ("sleep", SETTLE_MS)

    def check_pointer_value(tag, when, values, whole=False):
        text = pointer_value_text()
        check(text is not None and text_shows(text, values),
              "%s: %s the pointer's hint block shows the value %s (%r)" % (tag, when, fmt(values), text))
        if whole:
            check(is_whole_text(text), "%s: %s the hint block's value is a whole number (%r)" % (tag, when, text))

    def release_and_undo(tag, read, before, count=0, whole=False):
        """Releases and undoes the stroke; with count, the pointer's hint block must show the first
        count values after the release and again after the undo."""
        g = QCursor.pos()
        gmouse(QEvent.MouseButtonRelease, g, Qt.LeftButton, Qt.NoButton)
        yield ("sleep", STROKE_MS)
        if count:
            check_pointer_value(tag, "after the release", read()[:count], whole)
        if read() != before:
            send_key(Qt.Key_Z, Qt.ControlModifier)
            yield ("sleep", SETTLE_MS)
        check(read() == before, "%s: the knob is back at %s after the stroke (%s)" % (tag, fmt(before), fmt(read())))
        if count:
            check_pointer_value(tag, "after Ctrl+Z", before[:count], whole)

    def check_whole_readout(tag, when):
        text = readout_text()
        check(is_whole_text(text), "%s: %s the readout is a whole number (%r)" % (tag, when, text))
        r = ruler()
        labels = list(r.property("editModeRulerLabels") or []) if r is not None else []
        check(bool(labels) and all(is_whole_text(l) for l in labels),
              "%s: %s every ruler label is a whole number (%r)" % (tag, when, labels))

    def graphic_image():
        g = ruler() or gear_arc()
        return g.image if g is not None else None

    def graphic_and_gears(tag, name, read, want_ruler, values, dim=0, whole=False):
        """Presses, checks the graphic kind and the readout, then steps through the four gears,
        reading the readout after every move, and regears with a bare Ctrl press."""
        before = read()
        count = len(values)
        start = graph_point()
        yield from press()
        check(reveal_shown(), "%s: the reveal comes up on the press" % tag)
        shows_ruler = ruler() is not None
        if want_ruler:
            check(shows_ruler, "%s: the reveal shows the ruler" % tag)
            r = ruler()
            if r is not None:
                needle = r.property("editModeRulerValue")
                check(needle is not None and abs(needle - values[dim]) <= max(1e-3, abs(values[dim]) * 1e-3),
                      "%s: the ruler's needle is at the knob's value (%r vs %r)" % (tag, needle, values[dim]))
        else:
            check(not shows_ruler, "%s: the reveal shows a disc, not the ruler" % tag)
            check(gear_arc() is not None, "%s: the gear arc is drawn under the disc" % tag)
            pair = disc_lower_half_on_screen()
            check(pair is not None and same_rgb(*pair),
                  "%s: the disc's lower half is on screen as the disc draws it (screen %s, disc %s)"
                  % (tag, "#%06x" % (pair[0] & 0xffffff) if pair else None, "#%06x" % (pair[1] & 0xffffff) if pair else None))
        check_no_theme_background(tag)
        text = readout_text()
        check(text is not None and readout_shows(values),
              "%s: the readout box shows the value %s (%r)" % (tag, fmt(values), text))
        if whole:
            check_whole_readout(tag, "at the press,")
        box = visible_child("ColorTrackballReadoutBox")
        press_image = box.image if box is not None else None
        shoot(reveal_window(), name + "-press", "%s: the reveal at the press, readout box under the graphic" % tag)

        x = start.x()
        for label, mod_name, mods in GEARS:
            mods = gear_mods(mods)
            x += GEAR_STEP_PX
            gmouse(QEvent.MouseMove, QPoint(x, start.y()), Qt.NoButton, Qt.LeftButton, mods)
            yield ("sleep", SETTLE_MS)
            lit, _ = gear_shown()
            check(lit == gear_caption(label), "%s, %s: the gear segment %s is lit (%r)" % (tag, mod_name, gear_caption(label), lit))
            now = read()[:count]
            check(readout_shows(now), "%s, %s: mid-stroke the readout box shows the live value %s (%r)"
                  % (tag, mod_name, fmt(now), readout_text()))
            if whole:
                check_whole_readout(tag, "with %s held," % mod_name)
            shoot(reveal_window(), "%s-gear-%s" % (name, mod_name),
                  "%s mid-stroke with %s held: the %s segment lit" % (tag, mod_name, gear_caption(label)))
        check(read()[:count] != before[:count], "%s: the stroke moved the knob (%s to %s)" % (tag, fmt(before), fmt(read())))
        box = visible_child("ColorTrackballReadoutBox")
        check(press_image is not None and box is not None and box.image != press_image,
              "%s: the readout box is redrawn with the new value" % tag)

        x += GEAR_STEP_PX
        gmouse(QEvent.MouseMove, QPoint(x, start.y()), Qt.NoButton, Qt.LeftButton, Qt.NoModifier)
        yield ("sleep", SETTLE_MS)
        held = read()
        at_one = graphic_image()
        win = main_window()
        QApplication.sendEvent(win, QKeyEvent(QEvent.KeyPress, Qt.Key_Control, Qt.ControlModifier))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        lit, _ = gear_shown()
        regeared = graphic_image()
        check(lit == gear_caption("x0.1"), "%s: a bare Ctrl press with no move lights %s (%r)" % (tag, gear_caption("x0.1"), lit))
        check(at_one is not None and regeared is not None and regeared != at_one,
              "%s: the bare Ctrl press redraws the graphic" % tag)
        check(read() == held, "%s: the bare Ctrl press leaves the knob at %s (%s)" % (tag, fmt(held), fmt(read())))
        QApplication.sendEvent(win, QKeyEvent(QEvent.KeyRelease, Qt.Key_Control, Qt.NoModifier))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        lit, _ = gear_shown()
        check(lit == gear_caption("x1"), "%s: releasing Ctrl lights %s again (%r)" % (tag, gear_caption("x1"), lit))
        yield from release_and_undo(tag, read, before, count, whole)

    def steps():
        gt.section("setup")
        ok = yield ("until", lambda: node_graph_view() is not None and main_window() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        win = main_window()
        win.activateWindow()
        win.raise_()
        yield ("until", lambda: win.isActiveWindow(), 10.0)
        report("NOTE binary %s, screen %s, DPI scale %.3f"
               % (QApplication.applicationFilePath(), fmt_rect(screen_rect()), dpi_scale()))
        gt.close_all_panels()
        set_pref("editModeFeedback", FEEDBACK_CROSSHAIR)
        set_pref("editModeHintDisplay", 0)
        check(get_pref("editModeRotateClockwise") is True, "editModeRotateClockwise is on by default")
        set_pref("editModeRotateClockwise", True)

        blur = create(BLUR_ID, 0, 0)
        transform = create(TRANSFORM_ID, 200, 0)
        grade = create(GRADE_ID, 400, 0)
        framehold = create(FRAMEHOLD_ID, 600, 0)
        yield ("until", lambda: all(panel_of(n) is not None for n in (blur, transform, grade, framehold)), 20.0)
        yield ("sleep", PANEL_MS)
        for n in (blur, transform, grade, framehold):
            require(panel_of(n) is not None, "%s panel opened" % n.getLabel())

        setv(blur, "size", 12.0, 12.0)
        setv(transform, "rotate", 30.0)
        setv(transform, "scale", 1.5, 1.5)
        setv(transform, "translate", 20.0, -10.0)
        setv(transform, "transformAmount", 0.75)
        setv(framehold, "increment", 5)

        def read_gain():
            return val(grade, GAIN)

        # ---- graphics and gears ---------------------------------------------------------------
        gt.section("graphics")
        if engage_on(blur, "size"):
            yield ("sleep", SETTLE_MS)
            yield from graphic_and_gears("Blur size", "blur-size", lambda: val(blur, "size"), True, val(blur, "size"))
        leave()
        yield ("sleep", SETTLE_MS)

        if engage_on(transform, "rotate"):
            yield ("sleep", SETTLE_MS)
            yield from graphic_and_gears("Transform rotate", "transform-rotate", lambda: val(transform, "rotate"),
                                         True, val(transform, "rotate"))
            send_key(Qt.Key_E)
            yield ("sleep", SETTLE_MS)
            check(hud_knob() == title_of(transform, "scale"), "E switches the Transform group to scale (%r)" % hud_knob())
            yield from graphic_and_gears("Transform scale", "transform-scale", lambda: val(transform, "scale"),
                                         True, val(transform, "scale"))
            send_key(Qt.Key_Q)
            yield ("sleep", SETTLE_MS)
            check(hud_knob() == title_of(transform, "translate"), "Q switches the Transform group to translate (%r)" % hud_knob())
            yield from graphic_and_gears("Transform translate (pad)", "transform-pad", lambda: val(transform, "translate"),
                                         False, val(transform, "translate"))
        leave()
        yield ("sleep", SETTLE_MS)

        if engage_on(transform, "transformAmount"):
            yield ("sleep", SETTLE_MS)
            yield from graphic_and_gears("Transform transformAmount", "generic", lambda: val(transform, "transformAmount"),
                                         True, val(transform, "transformAmount"))
        leave()
        yield ("sleep", SETTLE_MS)

        if engage_on(grade, GAIN, colour=True):
            yield ("sleep", SETTLE_MS)
            yield from graphic_and_gears("Grade gain", "grade-gain", read_gain, False, read_gain()[:3])
        leave()
        yield ("sleep", SETTLE_MS)

        # ---- int knob -------------------------------------------------------------------------
        gt.section("int")
        if engage_on(framehold, "increment"):
            yield ("sleep", SETTLE_MS)
            yield from graphic_and_gears("FrameHold increment", "int", lambda: val(framehold, "increment"),
                                         True, val(framehold, "increment"), whole=True)
        leave()
        yield ("sleep", SETTLE_MS)

        # ---- rotate direction -----------------------------------------------------------------
        gt.section("rotate")
        for clockwise, expect_delta, right_pill in ((True, -10.0, CLOCKWISE), (False, 10.0, COUNTER_CLOCKWISE)):
            tag = "editModeRotateClockwise %s" % ("on" if clockwise else "off")
            set_pref("editModeRotateClockwise", clockwise)
            check(get_pref("editModeRotateClockwise") is clockwise, "%s: the preference reads back" % tag)
            setv(transform, "rotate", 0.0)
            if engage_on(transform, "rotate"):
                yield ("sleep", SETTLE_MS)
                start = graph_point()
                yield from press()
                r = ruler()
                check(r is not None, "%s: the rotate reveal is the ruler" % tag)
                if r is not None:
                    reversed_tape = bool(r.property("editModeRulerReversed"))
                    check(reversed_tape == clockwise,
                          "%s: the tape's values %s to the right" % (tag, "fall" if clockwise else "rise"))
                pills = reveal_pill_texts()
                check(pills[0] == right_pill, "%s: the right pill reads %r (%r)" % (tag, right_pill, pills[0]))
                for k in range(1, 9):
                    gmouse(QEvent.MouseMove, QPoint(start.x() + 5 * k, start.y()), Qt.NoButton, Qt.LeftButton)
                yield ("sleep", SETTLE_MS)
                shoot(reveal_window(), "rotate-%s" % ("clockwise" if clockwise else "counter-clockwise"),
                      "Transform rotate, %s, 40 px right into the stroke" % tag)
                gmouse(QEvent.MouseButtonRelease, QPoint(start.x() + 40, start.y()), Qt.LeftButton, Qt.NoButton)
                yield ("sleep", STROKE_MS)
                got = val(transform, "rotate")[0]
                check(abs(got - expect_delta) <= 0.02, "%s: 40 px right turns rotate by %+.1f (%.4g)" % (tag, expect_delta, got))
                send_key(Qt.Key_Z, Qt.ControlModifier)
                yield ("sleep", SETTLE_MS)
            leave()
            yield ("sleep", SETTLE_MS)
        set_pref("editModeRotateClockwise", True)

        # ---- hint levels ----------------------------------------------------------------------
        gt.section("hints")
        for level, level_name in HINT_LEVELS:
            set_pref("editModeHintDisplay", level)
            expert = level_name == "expert"
            for tag, name, node, knob, colour, read in (
                    ("Blur size", "blur-size", blur, "size", False, lambda: val(blur, "size")),
                    ("Grade gain", "grade-gain", grade, GAIN, True, read_gain)):
                full = "%s, %s" % (tag, level_name)
                if engage_on(node, knob, colour):
                    if colour:
                        # C mode has no direction pills at any level, so S stands in for the disc.
                        send_key(Qt.Key_S)
                    yield ("sleep", SETTLE_MS)
                    before = read()
                    yield from press()
                    pills = reveal_pill_texts()
                    lit, captions = gear_shown()
                    if expert:
                        check(not any(pills), "%s: no direction pills (%r)" % (full, pills))
                        check(captions is False, "%s: the gear captions are hidden" % full)
                    else:
                        check(any(pills), "%s: the direction pills show (%r)" % (full, pills))
                        check(captions is True, "%s: the gear captions show" % full)
                    check(lit == gear_caption("x1"), "%s: the segments stay, x1 lit (%r)" % (full, lit))
                    check(readout_text(), "%s: the readout box still shows the value (%r)" % (full, readout_text()))
                    shoot(reveal_window(), "hint-%s-%s" % (level_name, name), "%s: the reveal at the press" % full)
                    yield from release_and_undo(full, read, before)
                leave()
                yield ("sleep", SETTLE_MS)
                drop_stale_wrappers()
        set_pref("editModeHintDisplay", 0)

        # ---- widget cursor --------------------------------------------------------------------
        gt.section("widget-cursor")
        set_pref("editModeFeedback", FEEDBACK_WIDGET)
        park = graph_point()
        if engage_on(blur, "size"):
            QCursor.setPos(park)
            yield ("sleep", SETTLE_MS)
            r = ruler()
            check(r is not None and bool(r.property("editModeRulerCompact")),
                  "Widget cursor, Blur size: the graphic is the compact ruler")
            check(not any(reveal_pill_texts()), "Widget cursor, Blur size: no side pills (%r)" % (reveal_pill_texts(),))
            check(readout_shows(val(blur, "size")), "Widget cursor, Blur size: the readout shows %s (%r)"
                  % (fmt(val(blur, "size")), readout_text()))
            check_no_theme_background("Widget cursor, Blur size")
            shoot(reveal_window(), "widget-cursor-blur-size", "Widget cursor, Blur size: compact ruler with the readout under it")
            before = val(blur, "size")
            yield from press()
            start = QCursor.pos()
            for k in range(1, 4):
                gmouse(QEvent.MouseMove, QPoint(start.x() + 10 * k, start.y()), Qt.NoButton, Qt.LeftButton)
                yield ("sleep", STROKE_MS)
                now = val(blur, "size")
                check(readout_shows(now), "Widget cursor, Blur size: mid-stroke the readout shows %s (%r)" % (fmt(now), readout_text()))
            check(val(blur, "size") != before, "Widget cursor, Blur size: the stroke moved the knob")
            gmouse(QEvent.MouseButtonRelease, QCursor.pos(), Qt.LeftButton, Qt.NoButton)
            yield ("sleep", STROKE_MS)
            now = val(blur, "size")
            check(readout_shows(now), "Widget cursor, Blur size: after the release the readout shows %s (%r)" % (fmt(now), readout_text()))
            send_key(Qt.Key_Z, Qt.ControlModifier)
            yield ("sleep", SETTLE_MS)
            check(val(blur, "size") == before, "Widget cursor, Blur size: Ctrl+Z restores %s (%s)" % (fmt(before), fmt(val(blur, "size"))))
            check(readout_shows(before), "Widget cursor, Blur size: after Ctrl+Z the readout shows %s (%r)" % (fmt(before), readout_text()))
        leave()
        yield ("sleep", SETTLE_MS)
        if engage_on(grade, GAIN, colour=True):
            QCursor.setPos(park)
            yield ("sleep", SETTLE_MS)
            check(ruler() is None and gear_arc() is not None, "Widget cursor, Grade gain: the disc with its gear arc")
            shoot(reveal_window(), "widget-cursor-grade-gain", "Widget cursor, Grade gain: the disc with the gear arc")
        leave()
        yield ("sleep", SETTLE_MS)

        # ---- crosshair only -------------------------------------------------------------------
        gt.section("crosshair-only")
        set_pref("editModeFeedback", FEEDBACK_CROSSHAIR_ONLY)
        tag = "Crosshair only, Blur size"
        if engage_on(blur, "size"):
            yield ("sleep", SETTLE_MS)
            before = val(blur, "size")
            check_pointer_value(tag, "engaged,", before)
            yield from press()
            check(not reveal_shown(), "%s: no graphic comes up on the press" % tag)
            check_pointer_value(tag, "at the press", before)
            block = pointer_block()
            press_image = block.image if block is not None else None
            start = QCursor.pos()
            for k in range(1, 4):
                gmouse(QEvent.MouseMove, QPoint(start.x() + 10 * k, start.y()), Qt.NoButton, Qt.LeftButton)
                yield ("sleep", STROKE_MS)
                check_pointer_value(tag, "mid-stroke", val(blur, "size"))
            check(val(blur, "size") != before, "%s: the stroke moved the knob" % tag)
            block = pointer_block()
            check(press_image is not None and block is not None and block.image != press_image,
                  "%s: the hint block is redrawn with the new value" % tag)
            for w in QApplication.topLevelWidgets():
                if w.objectName() == "ColorTrackballHudWindow" and w.isVisible():
                    shoot(w, "crosshair-only-blur-size", "%s mid-stroke: the value line in the pointer's hint block" % tag)
                    break
            yield from release_and_undo(tag, lambda: val(blur, "size"), before, 2)
        leave()
        yield ("sleep", SETTLE_MS)
        set_pref("editModeHintDisplay", 2)
        tag = "Crosshair only, Expert, Blur size"
        if engage_on(blur, "size"):
            yield ("sleep", SETTLE_MS)
            before = val(blur, "size")
            check_pointer_value(tag, "engaged,", before)
            yield from press()
            check_pointer_value(tag, "at the press", before)
            yield from release_and_undo(tag, lambda: val(blur, "size"), before)
        leave()
        yield ("sleep", SETTLE_MS)
        set_pref("editModeHintDisplay", 0)

        set_pref("editModeFeedback", FEEDBACK_CROSSHAIR)
        check(not engaged(), "the run ends with no override cursor")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
            f.write("FAIL script error: " + traceback.format_exc() + "\n")
        os._exit(1)
