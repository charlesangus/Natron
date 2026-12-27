"""Evidence for the Edit Mode pie menu in the real application.

Run with:
    docker exec natron-dev bash -c 'cd <tree> && \
        NATRON_GUI_TEST_OUT=build/m1037-shots GUI_TEST_TIMEOUT=900 \
        Tests/gui/run-gui-test.sh Tests/gui/m1037_edit_mode_pie.py <Natron binary or AppImage>'

Every key is a real key event on the main window and the pointer is moved with QCursor.setPos,
with a matching move event so the pie reads the same point. A hold waits past the tracker's real
delay with the event loop running.

Sections, each with numbers and captioned screenshots (a NOTE "caption" line precedes each SHOT):
- tap: a quick Ctrl+E over Blur size engages it, a second one exits.
- transform: with the mode off, holding Ctrl+E over the Transform's panel opens the pie of its
  page with one Skew box; flicking to Rotate and releasing engages rotate. With the mode on, the
  pie marks Rotate as current and a flick to Translate moves the mode there.
- grade: the same with the Grade's colour knobs, Gain then Gamma.
- colorcorrect: clicking Master opens its grid around the same centre; Gain there engages the
  Master gain. With the mode on, releasing on Shadows keeps its grid up and a click on Gamma
  picks it.
- cancel: releasing in the centre closes the pie and engages the mode on the default knob, or keeps it on and moves it there; Esc with a
  box lit closes the pie and leaves the mode as it was, off and on.
- corners: held at each corner of the screen, the pie stays on screen and a flick measured from
  its centre picks a knob.
- memory: Blur size locked to y keeps that lock after the pie picks another knob and size again,
  and after exiting and tapping back in; a stroke then moves y only.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 850
SETTLE_MS = 400
PANEL_MS = 900
STROKE_MS = 150
# Well under the tracker's 80 ms hold delay.
TAP_MS = 20
# Well past the tracker's hold delay, so the pie is up before anything reads it.
HOLD_MS = 600
FLICK_MS = 150
# The X server delivers the move from QCursor.setPos() asynchronously. Arriving after a
# synthetic press, that buttonless real move reads as a release Edit Mode never saw, which
# ends the stroke before it starts.
POINTER_SETTLE_MS = 300

PIE_NAME = "EditModePieMenu"
MORE = "More"

BLUR_ID = "Blur"
TRANSFORM_ID = "Transform"
GRADE_ID = "Grade"
COLORCORRECT_ID = "ColorCorrect"

try:
    import faulthandler
    import gc

    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, QRect, Qt
    from PySide6.QtGui import QCursor, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QMainWindow, QScrollArea, QWidget

    import shiboken6

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def dpi_scale():
        return QGuiApplication.primaryScreen().logicalDotsPerInchY() / 96.0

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

    # ---- application widgets -------------------------------------------------------------------

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def first_named(name, visible_only=False):
        for w in QApplication.allWidgets():
            try:
                if w.objectName() != name:
                    continue
                if visible_only and not w.isVisible():
                    continue
                return w
            except RuntimeError:
                continue
        return None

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

    def point_over_knob(node, name):
        """A global point over the knob in node's panel, with the panel under it, or None."""
        panel = panel_of(node)
        if panel is None:
            return None
        w = knob_widget(panel, name)
        if w is None:
            return None
        g = widget_centre(w)
        return g if is_inside(QApplication.widgetAt(g), panel) else None

    def set_pref(name, value):
        NatronEngine.natron.getSettings().getParam(name).set(value)
        QApplication.processEvents()

    def drop_stale_wrappers():
        """Collects Python wrappers nothing refers to any more.

        Shiboken maps C++ addresses to wrappers; a wrapper that outlives its widget can be handed
        back for a new widget at the same address, already marked deleted."""
        gc.collect()

    # ---- screenshots -------------------------------------------------------------------------

    def shoot(w, name, caption, pad=12):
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

    # ---- input -------------------------------------------------------------------------------

    def gmouse(kind, g, button, buttons, mods=Qt.NoModifier):
        w = main_window()
        local = QPointF(w.mapFromGlobal(g))
        QApplication.sendEvent(w, QMouseEvent(kind, local, QPointF(w.mapToGlobal(local)), button, buttons, mods))
        QApplication.processEvents()

    def send_key(key, mods=Qt.NoModifier):
        target = main_window()
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyPress, key, mods))
        QApplication.sendEvent(target, QKeyEvent(QEvent.KeyRelease, key, mods))
        QApplication.processEvents()

    def activate():
        win = main_window()
        win.activateWindow()
        QApplication.processEvents()
        return win

    def put_pointer(g):
        QCursor.setPos(g)
        QApplication.processEvents()
        yield ("sleep", POINTER_SETTLE_MS)

    def shortcut_down():
        QTest.keyPress(activate(), Qt.Key_E, Qt.ControlModifier)
        QApplication.processEvents()

    def shortcut_up():
        QTest.keyRelease(main_window(), Qt.Key_E, Qt.ControlModifier)
        QApplication.processEvents()

    def tap():
        shortcut_down()
        yield ("sleep", TAP_MS)
        shortcut_up()
        yield ("sleep", SETTLE_MS)

    def engaged():
        return QApplication.overrideCursor() is not None

    def value_row_highlighted():
        # The pie drops the mode's override cursor, so under it the engaged value knob's row
        # outline is what shows the mode is still on.
        return first_named("EditModeRowHighlight", True) is not None

    def leave():
        if engaged():
            send_key(Qt.Key_Escape)
        QApplication.processEvents()

    def hud_knob():
        w = first_named("ColorTrackballHudBlock", True)
        return w.property("trackballHudKnob") if w is not None else None

    def title_of(node, knob_name):
        return "%s: %s" % (node.getScriptName(), knob_name)

    # ---- the pie -----------------------------------------------------------------------------

    def pie_widget():
        for w in QApplication.topLevelWidgets():
            try:
                if w.objectName() == PIE_NAME and w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def pie_state():
        """The open pie's properties as plain values, or None when no pie is up."""
        w = pie_widget()
        if w is None:
            return None
        c = w.property("ringCentre")
        g = global_rect(w)
        return {
            "entries": [str(s) for s in (w.property("entries") or [])],
            "lit": int(w.property("litIndex")),
            "litLabel": str(w.property("litLabel") or ""),
            "current": int(w.property("currentIndex")),
            "depth": int(w.property("depth")),
            "path": [str(s) for s in (w.property("path") or [])],
            "title": str(w.property("title") or ""),
            "centre": (c.x(), c.y()),
            "boxes": [r.toRect() if hasattr(r, "toRect") else r for r in (w.property("entryRects") or [])],
            "rect": (g.x(), g.y(), g.width(), g.height()),
        }

    def pie_open():
        return pie_state() is not None

    def box_point(state, index):
        return state["boxes"][index].center()

    def click_here():
        p = QCursor.pos()
        gmouse(QEvent.MouseButtonPress, p, Qt.LeftButton, Qt.LeftButton)
        gmouse(QEvent.MouseButtonRelease, p, Qt.LeftButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)

    def move_to(g):
        QCursor.setPos(g)
        gmouse(QEvent.MouseMove, g, Qt.NoButton, Qt.NoButton)
        yield ("sleep", FLICK_MS)

    def flick(index, open_group=False):
        """Moves onto box index of the open grid, clicking it when open_group is set."""
        state = pie_state()
        if state is None or not (0 <= index < len(state["entries"])) or index >= len(state["boxes"]):
            return False
        yield from move_to(box_point(state, index))
        if open_group:
            yield from click_here()
        return True

    def show_entry(label):
        """Brings label into the open grid, descending through More grids, and returns its index."""
        for _ in range(4):
            state = pie_state()
            if state is None:
                return -1
            if label in state["entries"]:
                return state["entries"].index(label)
            if MORE not in state["entries"]:
                return -1
            depth = state["depth"]
            yield from flick(state["entries"].index(MORE), True)
            after = pie_state()
            if after is None or after["depth"] != depth + 1:
                return -1
        return -1

    def light(label, open_group=False):
        """Lights label's box in the open pie, or opens its grid; true when the pie reports it."""
        index = yield from show_entry(label)
        if index < 0:
            state = pie_state()
            report("NOTE %r is not in the pie (%r)" % (label, state["entries"] if state else None))
            return False
        yield from flick(index, open_group)
        state = pie_state()
        if open_group:
            return state is not None and label in state["path"]
        return state is not None and state["litLabel"] == label

    def hold_at(g, tag):
        """Holds the shortcut with the pointer at g; true when the pie comes up."""
        yield from put_pointer(g)
        shortcut_down()
        yield ("sleep", HOLD_MS)
        if pie_open():
            return check(True, "%s: holding Ctrl+E opens the pie" % tag)
        shortcut_up()
        yield ("sleep", SETTLE_MS)
        return check(False, "%s: holding Ctrl+E opens the pie" % tag)

    def release():
        shortcut_up()
        yield ("sleep", SETTLE_MS)

    def pick(g, label, tag, beyond_group=None):
        """Holds at g, flicks to label (through group beyond_group's grid when given), releases."""
        if not (yield from hold_at(g, tag)):
            return False
        if beyond_group is not None:
            ok = yield from light(beyond_group, True)
            check(ok, "%s: clicking %s opens its grid" % (tag, beyond_group))
        ok = yield from light(label)
        check(ok, "%s: the flick lights %s" % (tag, label))
        yield from release()
        check(not pie_open(), "%s: releasing closes the pie" % tag)
        return ok

    def panel_point(node):
        """A point over node's panel, with only that panel open."""
        gt.close_all_panels()
        raise_panel(node)
        yield ("until", lambda: panel_of(node) is not None, 10.0)
        yield ("sleep", PANEL_MS)
        panel = panel_of(node)
        if panel is None:
            return None
        g = widget_centre(panel)
        return g if is_inside(QApplication.widgetAt(g), panel) else None

    # ---- strokes -----------------------------------------------------------------------------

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

    def stroke_moves(node, name, tag):
        """Drags right on the node graph and undoes it; returns which dimensions the drag moved."""
        start = widget_centre(node_graph_view())
        yield from put_pointer(start)
        before = val(node, name)
        gmouse(QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        yield ("sleep", SETTLE_MS)
        for k in range(1, 4):
            gmouse(QEvent.MouseMove, QPoint(start.x() + 12 * k, start.y()), Qt.NoButton, Qt.LeftButton)
            yield ("sleep", STROKE_MS)
        after = val(node, name)
        gmouse(QEvent.MouseButtonRelease, QCursor.pos(), Qt.LeftButton, Qt.NoButton)
        yield ("sleep", STROKE_MS)
        if val(node, name) != before:
            send_key(Qt.Key_Z, Qt.ControlModifier)
            yield ("sleep", SETTLE_MS)
        check(val(node, name) == before, "%s: Ctrl+Z puts %s back" % (tag, name))
        return [d for d in range(len(before)) if after[d] != before[d]]

    # ---- sections ----------------------------------------------------------------------------

    def tap_section(blur):
        gt.section("tap")
        yield from panel_point(blur)
        g = point_over_knob(blur, "size")
        require(g is not None, "the pointer can rest on Blur size")
        yield from put_pointer(g)
        yield from tap()
        check(engaged() and hud_knob() == title_of(blur, "size"),
              "a tap over Blur size engages it (HUD title %r)" % hud_knob())
        check(not pie_open(), "a tap opens no pie")
        yield from tap()
        check(not engaged(), "a second tap exits the mode")
        check(not pie_open(), "the second tap opens no pie")

    def transform_section(transform):
        gt.section("transform")
        g = yield from panel_point(transform)
        require(g is not None, "the pointer can rest on the Transform's panel")
        tag = "Transform, mode off"
        if (yield from hold_at(g, tag)):
            state = pie_state()
            entries = state["entries"]
            report("NOTE Transform pie entries %r" % entries)
            check("Translate" in entries and "Rotate" in entries, "%s: the pie holds Translate and Rotate" % tag)
            check("Skew X" not in entries and "Skew Y" not in entries, "%s: no separate skew boxes" % tag)
            ok = yield from light("Rotate")
            check(ok, "%s: the flick lights Rotate" % tag)
            shoot(pie_widget(), "pie-transform", "the pie on the Transform's page, Rotate lit")
            yield from release()
            check(not pie_open(), "%s: releasing closes the pie" % tag)
        check(engaged() and hud_knob() == title_of(transform, "rotate"),
              "%s: releasing on Rotate engages rotate (HUD title %r)" % (tag, hud_knob()))

        tag = "Transform, mode on"
        if (yield from hold_at(g, tag)):
            state = pie_state()
            want = state["entries"].index("Rotate") if "Rotate" in state["entries"] else -2
            check(state["current"] == want, "%s: the pie marks Rotate as current (%d, expected %d)" % (tag, state["current"], want))
            check(value_row_highlighted(), "%s: the mode stays on while the pie is up (rotate's row keeps its outline)" % tag)
            ok = yield from light("Translate")
            check(ok, "%s: the flick lights Translate" % tag)
            yield from release()
        check(engaged() and hud_knob() == title_of(transform, "translate"),
              "%s: releasing on Translate moves the mode there (HUD title %r)" % (tag, hud_knob()))
        leave()
        yield ("sleep", SETTLE_MS)

    def grade_section(grade):
        gt.section("grade")
        g = yield from panel_point(grade)
        require(g is not None, "the pointer can rest on the Grade's panel")
        tag = "Grade, mode off"
        if (yield from hold_at(g, tag)):
            report("NOTE Grade pie entries %r" % pie_state()["entries"])
            ok = yield from light("Gain")
            check(ok, "%s: the flick lights Gain" % tag)
            shoot(pie_widget(), "pie-grade", "the pie on the Grade's page, Gain lit")
            yield from release()
        check(engaged() and hud_knob() == "Gain", "%s: releasing on Gain engages it (HUD title %r)" % (tag, hud_knob()))

        tag = "Grade, mode on"
        ok = yield from pick(g, "Gamma", tag)
        check(ok and engaged() and hud_knob() == "Gamma",
              "%s: releasing on Gamma moves the mode there (HUD title %r)" % (tag, hud_knob()))
        leave()
        yield ("sleep", SETTLE_MS)

    def colorcorrect_section(cc):
        gt.section("colorcorrect")
        g = yield from panel_point(cc)
        require(g is not None, "the pointer can rest on the ColorCorrect's panel")
        tag = "ColorCorrect, mode off"
        if (yield from hold_at(g, tag)):
            state = pie_state()
            report("NOTE ColorCorrect pie entries %r" % state["entries"])
            for group in ("Master", "Shadows", "Midtones", "Highlights"):
                check(group in state["entries"], "%s: the pie holds a %s box" % (tag, group))
            shoot(pie_widget(), "pie-colorcorrect", "the pie on the ColorCorrect's page, with its group boxes")
            top_centre = state["centre"]
            ok = yield from light("Master", True)
            state = pie_state()
            check(ok and state["depth"] == 1 and state["path"] == ["Master"],
                  "%s: clicking Master opens its grid (%r)" % (tag, state["path"] if state else None))
            if state is not None:
                for name in ("Saturation", "Contrast", "Gamma", "Gain", "Offset"):
                    check(name in state["entries"], "%s: the Master grid holds %s" % (tag, name))
                check(state["title"] == "Master", "%s: the Master grid's centre reads Master (%r)" % (tag, state["title"]))
                check(abs(state["centre"][0] - top_centre[0]) <= 2 and abs(state["centre"][1] - top_centre[1]) <= 2,
                      "%s: the Master grid keeps the pie's centre (%r, %r)" % (tag, state["centre"], top_centre))
            ok = yield from light("Gain")
            check(ok, "%s: the flick lights Gain in the Master grid" % tag)
            shoot(pie_widget(), "pie-colorcorrect-master-ring", "the nested Master grid of the ColorCorrect, Gain lit")
            yield from release()
            check(not pie_open(), "%s: releasing closes the pie" % tag)
        check(engaged() and hud_knob() == "Gain", "%s: releasing on Gain engages the Master gain (HUD title %r)" % (tag, hud_knob()))

        tag = "ColorCorrect, mode on"
        if (yield from hold_at(g, tag)):
            ok = yield from light("Shadows")
            check(ok, "%s: the flick lights Shadows" % tag)
            yield from release()
            state = pie_state()
            check(state is not None and state["depth"] == 1 and state["path"] == ["Shadows"],
                  "%s: releasing on Shadows keeps the pie up with its grid (%r)" % (tag, state["path"] if state else None))
            if state is not None:
                ok = yield from light("Gamma")
                check(ok, "%s: moving lights Gamma in the Shadows grid" % tag)
                p = QCursor.pos()
                gmouse(QEvent.MouseButtonPress, p, Qt.LeftButton, Qt.LeftButton)
                gmouse(QEvent.MouseButtonRelease, p, Qt.LeftButton, Qt.NoButton)
                yield ("sleep", SETTLE_MS)
                check(not pie_open(), "%s: the click closes the pie" % tag)
            if pie_open():
                send_key(Qt.Key_Escape)
        check(engaged() and hud_knob() == "Gamma", "%s: the click on Gamma moves the mode there (HUD title %r)" % (tag, hud_knob()))
        leave()
        yield ("sleep", SETTLE_MS)

    def cancel_section(transform):
        gt.section("cancel")
        g = yield from panel_point(transform)
        require(g is not None, "the pointer can rest on the Transform's panel")
        for mode_on in (False, True):
            if mode_on:
                ok = yield from pick(g, "Rotate", "cancel setup")
                require(ok and engaged(), "the pie engages Transform rotate for the mode-on cancels")
            words = "on" if mode_on else "off"

            tag = "centre release, mode %s" % words
            if (yield from hold_at(g, tag)):
                state = pie_state()
                yield from move_to(QPoint(*state["centre"]))
                check(pie_state()["lit"] == -1, "%s: no box is lit in the centre" % tag)
                yield from release()
                check(not pie_open(), "%s: releasing in the centre closes the pie" % tag)
            check(engaged(),
                  "%s: releasing in the centre engages the mode and never turns it off (engaged %s)" % (tag, engaged()))
            report("NOTE %s: the centre release engages %r" % (tag, hud_knob()))
            if not mode_on:
                yield from tap()
                check(not engaged(), "%s: a tap turns the mode back off" % tag)
            want = hud_knob() if mode_on else None

            tag = "Esc, mode %s" % words
            if (yield from hold_at(g, tag)):
                ok = yield from light("Translate")
                check(ok, "%s: the flick lights Translate" % tag)
                send_key(Qt.Key_Escape)
                yield ("sleep", FLICK_MS)
                check(not pie_open(), "%s: Esc closes the pie" % tag)
                yield from release()
            check(engaged() == mode_on and (not mode_on or hud_knob() == want),
                  "%s: the mode is as it was (engaged %s, HUD title %r)" % (tag, engaged(), hud_knob()))
        leave()
        yield ("sleep", SETTLE_MS)

    def corners_section(transform):
        gt.section("corners")
        yield from panel_point(transform)
        s = screen_rect()
        check(s.width() == 1920 and s.height() == 1080, "the screen is 1920x1080 (%s)" % fmt_rect(s))
        corners = (
            ("top-left", QPoint(s.left() + 2, s.top() + 2)),
            ("top-right", QPoint(s.right() - 2, s.top() + 2)),
            ("bottom-left", QPoint(s.left() + 2, s.bottom() - 2)),
            ("bottom-right", QPoint(s.right() - 2, s.bottom() - 2)),
        )
        for name, g in corners:
            tag = "corner %s" % name
            if (yield from hold_at(g, tag)):
                state = pie_state()
                x, y, w, h = state["rect"]
                check(s.contains(QRect(x, y, w, h)), "%s: the pie %s is on screen" % (tag, fmt_rect(QRect(x, y, w, h))))
                check(state["centre"] != (g.x(), g.y()), "%s: the pie is moved in from the corner (%r)" % (tag, state["centre"]))
                yield from flick(0)
                lit = pie_state()["litLabel"]
                check(bool(lit), "%s: a flick from the pie's centre lights %r" % (tag, lit))
                yield from release()
                check(not pie_open(), "%s: releasing closes the pie" % tag)
            check(engaged(), "%s: the pick engages a knob (HUD title %r)" % (tag, hud_knob()))
            leave()
            yield ("sleep", SETTLE_MS)
            drop_stale_wrappers()

    def dimensions_broken(node, name, fold=False):
        """Whether the knob's dimensions are broken apart in node's panel, None without a switch.

        With fold, a broken knob's switch is clicked on the next event loop pass, since folding
        rebuilds the row and so deletes the button inside a direct click()."""
        panel = panel_of(node)
        w = knob_widget(panel, name) if panel is not None else None
        if w is None:
            return None
        y = widget_centre(w).y()
        for b in live_children(panel):
            try:
                if not (b.isVisible() and "Switch between a single value" in (b.toolTip() or "")):
                    continue
                top = b.mapToGlobal(QPoint(0, 0)).y()
                if not (top <= y <= top + b.height()):
                    continue
                broken = b.isChecked()
                if broken and fold:
                    QMetaObject.invokeMethod(b, "click", Qt.QueuedConnection)
                return broken
            except RuntimeError:
                continue
        return None

    def fold(node, name, when):
        """Folds the knob's dimensions if they are broken apart; node's panel must be open.

        The pie gives a broken-apart knob one box per axis, and a stroke locked to one axis breaks
        a folded knob apart, while the lock memory under test belongs to the folded knob's single box."""
        broken = dimensions_broken(node, name, fold=True)
        require(broken is not None, "the %s knob has a dimension switch" % name)
        report("NOTE %s is %s %s" % (name, "broken apart" if broken else "folded", when))
        yield ("sleep", SETTLE_MS)
        drop_stale_wrappers()
        check(dimensions_broken(node, name) is False, "%s is folded %s (values %r)" % (name, when, val(node, name)))

    def memory_section(blur):
        gt.section("memory")
        g = yield from panel_point(blur)
        require(g is not None, "the pointer can rest on the Blur's panel")
        yield from fold(blur, "size", "at the start")
        g = yield from panel_point(blur)
        require(g is not None, "the pointer can rest on the Blur's panel again")
        tag = "Blur size lock"
        ok = yield from pick(g, "Size", tag)
        require(ok and engaged() and hud_knob() == title_of(blur, "size"), "the pie engages Blur size")
        send_key(Qt.Key_W)
        yield ("sleep", SETTLE_MS)
        moved = yield from stroke_moves(blur, "size", tag)
        check(moved == [1], "%s: W locks the stroke to y (moved dimensions %r)" % (tag, moved))

        yield from fold(blur, "size", "after the locked stroke")
        if (yield from hold_at(g, tag)):
            others = [e for e in pie_state()["entries"] if e not in ("Size", MORE)]
            other = others[0] if others else None
            report("NOTE Blur pie entries %r, moving to %r" % (pie_state()["entries"], other))
            if other is not None:
                ok = yield from light(other)
                check(ok, "%s: the flick lights %s" % (tag, other))
            yield from release()
        check(engaged() and hud_knob() != title_of(blur, "size"),
              "%s: the pie moves the mode off size (HUD title %r)" % (tag, hud_knob()))

        yield from fold(blur, "size", "before picking it again")
        ok = yield from pick(g, "Size", tag + ", picked again")
        check(ok and engaged() and hud_knob() == title_of(blur, "size"), "%s: the pie picks size again" % tag)
        moved = yield from stroke_moves(blur, "size", tag + ", picked again")
        check(moved == [1], "%s: picked again, the stroke still moves y only (%r)" % (tag, moved))

        leave()
        yield ("sleep", SETTLE_MS)
        yield from fold(blur, "size", "before the tap")
        k = point_over_knob(blur, "size")
        require(k is not None, "the pointer can rest on Blur size")
        yield from put_pointer(k)
        yield from tap()
        check(engaged() and hud_knob() == title_of(blur, "size"), "%s: a tap engages size again" % tag)
        moved = yield from stroke_moves(blur, "size", tag + ", after exiting")
        check(moved == [1], "%s: after exiting and tapping back in, the stroke moves y only (%r)" % (tag, moved))
        leave()
        yield ("sleep", SETTLE_MS)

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
        set_pref("editModeFeedback", 0)
        set_pref("editModeHintDisplay", 0)

        blur = create(BLUR_ID, 0, 0)
        transform = create(TRANSFORM_ID, 200, 0)
        grade = create(GRADE_ID, 400, 0)
        cc = create(COLORCORRECT_ID, 600, 0)
        setv(blur, "size", 12.0, 12.0)

        yield from tap_section(blur)
        drop_stale_wrappers()
        yield from transform_section(transform)
        drop_stale_wrappers()
        yield from grade_section(grade)
        drop_stale_wrappers()
        yield from colorcorrect_section(cc)
        drop_stale_wrappers()
        yield from cancel_section(transform)
        drop_stale_wrappers()
        yield from corners_section(transform)
        drop_stale_wrappers()
        yield from memory_section(blur)

        check(not pie_open(), "the run ends with no pie up")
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
