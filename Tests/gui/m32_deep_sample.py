"""GUI check of the DeepSample node's panel table, its viewer handle and its position picker, and that
the viewer's info bar no longer shows a deep sample label.

Graph: DeepConstant "Front" (red, one sample, depth keyed so frame 2 sits further back) and
DeepConstant "Back" (red, one sample, depth 10) cropped to the left half of the frame, both into a
DeepMerge, then DeepSample, then the Viewer. The left half of the frame holds two samples, the right
half one, so moving the position across the middle changes the table.

Checks:
  - with the panel open, setting Position fills the table: status "2 samples", a Z/ZBack header and
    one row per sample, matching the Samples knob's text;
  - stepping to frame 2 changes the first sample's Z;
  - dragging the Position handle in the viewer into the right half moves the knob and the table
    follows ("1 sample");
  - with the picker button on, Ctrl+click in the left half puts Position there and the table shows
    two samples again;
  - hovering the viewer over the deep image shows no deep label in the info bar.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh for the GL symlink/Xvfb setup):
    NATRON_GUI_TEST_OUT=build/m32-shots GUI_TEST_TIMEOUT=240 \
        Tests/gui/run-gui-test.sh Tests/gui/m32_deep_sample.py build/fast/App/Natron
Screenshots: m32-deep-sample-<panel|viewer|dragged|picked>.png.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 220
SETTLE_MS = 400
RENDER_MS = 1500
# The Viewer defaults to the ACES 2.0 SDR view, which desaturates the red; pick the plain view.
VIEW_NAME = "Un-tone-mapped"
RED = (0.8, 0.1, 0.1, 1.0)
FRONT_Z = {1: (1.0, 2.0), 2: (5.0, 6.0)}
BACK_Z = (10.0, 11.0)
PICKER_TOOLTIP = "To pick on a viewer"
# Rounding to the screen pixel plus a pixel of span measurement error, in screen pixels.
TOL_PX = 2.5

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Q_ARG, QMetaObject, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QMainWindow, QPushButton, QTableWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def visible_of(name):
        return [w for w in gt.widgets_of(name) if w.isVisible()]

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if gt.class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def named_visible(cls, name):
        for w in QApplication.allWidgets():
            try:
                if isinstance(w, cls) and w.objectName() == name and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def widget_shot(widget, name):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        pix = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height())
        path = os.path.join(gt.OUT, name + ".png")
        report(("SHOT " if pix.save(path) else "NOTE could not save ") + path)

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), QPointF(widget.mapToGlobal(QPointF(pos).toPoint())),
                                                   button, buttons, modifiers))
        QApplication.processEvents()

    def drag(widget, start, end, steps=6):
        start, end = QPointF(start), QPointF(end)
        send_mouse(widget, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        send_mouse(widget, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            send_mouse(widget, QEvent.MouseMove, start + (end - start) * (i / float(steps)), Qt.NoButton,
                       Qt.LeftButton)
        send_mouse(widget, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)

    def ctrl_click(widget, pos):
        pos = QPointF(pos)
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, Qt.ControlModifier)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, Qt.ControlModifier)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, Qt.ControlModifier)

    def is_red(c):
        return c.red() > c.green() + 60 and c.red() > c.blue() + 60

    def red_span(gl):
        """(x0, y0, x1, y1) of the red pixels in gl's coordinates, from a screen grab, or None."""
        origin = gl.mapToGlobal(QPoint(0, 0))
        img = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), gl.width(), gl.height()).toImage()
        xs, ys = [], []
        for y in range(img.height()):
            for x in range(0, img.width(), 2):
                if is_red(img.pixelColor(x, y)):
                    xs.append(x)
                    ys.append(y)
        if not xs:
            return None
        return min(xs), min(ys), max(xs) + 1, max(ys) + 1

    def choose_view():
        for w in gt.widgets_of("ComboBox"):
            try:
                if not w.isVisible():
                    continue
                items = [str(i) for i in (w.property("natronItems") or [])]
                if VIEW_NAME in items:
                    hold(w)
                    QMetaObject.invokeMethod(w, "setCurrentIndex", Q_ARG(int, items.index(VIEW_NAME)))
                    QApplication.processEvents()
                    return str(w.property("natronCurrentText")) == VIEW_NAME
            except RuntimeError:
                continue
        return False

    def strip_tags(text):
        return re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ").strip()

    def info_texts():
        """The visible info bar labels' text, tags stripped."""
        out = []
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) == "Label" and w.isVisible() and ancestor_of_class(w, "InfoViewerWidget") is not None:
                    out.append(strip_tags(w.text()))
            except RuntimeError:
                continue
        return out

    def table_state():
        """(status, header, rows) as the panel shows them, or None when the table is not visible."""
        status = named_visible(QLabel, "DeepSampleStatus")
        table = named_visible(QTableWidget, "DeepSampleTableWidget")
        if status is None or table is None:
            return None
        header = []
        for c in range(table.columnCount()):
            item = table.horizontalHeaderItem(c)
            header.append(item.text() if item is not None else "")
        rows = []
        for r in range(table.rowCount()):
            row = []
            for c in range(table.columnCount()):
                item = table.item(r, c)
                row.append(item.text() if item is not None else "")
            rows.append(row)
        return str(status.text()), header, rows

    def knob_text(sample):
        return str(sample.getParam("samples").getValue())

    def shown_text(state):
        status, header, rows = state
        lines = [status]
        if header:
            lines.append("\t".join(header))
        lines.extend("\t".join(r) for r in rows)
        return "\n".join(lines)

    def z_values(state):
        if state is None or not state[1] or state[1][0] != "Z":
            return []
        return sorted(float(r[0]) for r in state[2])

    def table_shows(sample, want_status):
        def ready():
            state = table_state()
            return state is not None and state[0] == want_status and shown_text(state) == knob_text(sample)
        return ready

    def picker_button(panel):
        for b in panel.findChildren(QPushButton):
            try:
                if b.isCheckable() and b.isVisible() and PICKER_TOOLTIP in (b.toolTip() or ""):
                    return hold(b)
            except RuntimeError:
                continue
        return None

    def steps():
        ok = yield ("until", lambda: bool(visible_of("NodeGraph")), STARTUP_TIMEOUT_S)
        require(ok, "node graph widget is up")
        win = main_window()
        require(win is not None, "found the main window")
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: win.isActiveWindow(), 10.0)
        require(ok, "the main window is active")
        gt.close_all_panels()

        viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(viewer is not None, "a Viewer node exists")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python viewer")

        front = app.createNode("DeepConstant")
        back = app.createNode("DeepConstant")
        crop = app.createNode("DeepCrop")
        merge = app.createNode("DeepMerge")
        require(None not in (front, back, crop, merge), "create the deep source graph", gt.plugin_problem("DeepConstant"))
        for node in (front, back):
            node.getParam("colorFront").set(*RED)
            node.getParam("colorBack").set(*RED)
            node.getParam("samples").setValue(1)
        for frame, (z, zback) in FRONT_Z.items():
            front.getParam("front").setValueAtTime(z, frame, 0)
            front.getParam("back").setValueAtTime(zback, frame, 0)
        back.getParam("front").setValue(BACK_Z[0])
        back.getParam("back").setValue(BACK_Z[1])

        py_viewer.seek(1)
        rod = front.getRegionOfDefinition(1, 0)
        fw, fh = rod.x2 - rod.x1, rod.y2 - rod.y1
        require(fw > 0 and fh > 0, "the DeepConstant has a frame (%r x %r)" % (fw, fh))
        bbox = crop.getParam("bbox")
        for d, v in enumerate((rod.x1, rod.y1, rod.x1 + 0.5 * fw, rod.y2)):
            bbox.setValue(v, d)
        require(crop.connectInput(0, back), "the DeepCrop reads the back DeepConstant")
        require(merge.connectInput(0, front), "the DeepMerge's A is the front DeepConstant")
        require(merge.connectInput(1, crop), "the DeepMerge's B is the cropped back DeepConstant")

        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        sample = app.createNode("DeepSample", -1, None, props)
        require(sample is not None, "create a DeepSample", gt.plugin_problem("DeepSample"))
        require(sample.connectInput(0, merge), "the DeepSample reads the DeepMerge")
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, sample), "the Viewer shows the DeepSample")

        left = (rod.x1 + 0.25 * fw, rod.y1 + 0.5 * fh)
        right = (rod.x1 + 0.75 * fw, rod.y1 + 0.5 * fh)
        sample.getParam("position").set(*left)
        ok = yield ("until", table_shows(sample, "2 samples"), POLL_TIMEOUT_S)
        state = table_state()
        report("NOTE table at frame 1: %r" % (state,))
        check(ok, "setting Position fills the table with two samples and matches the Samples knob (%r)" % (state,))
        check(state is not None and state[1][:2] == ["Z", "ZBack"], "the header starts with Z and ZBack (%r)"
              % (state[1] if state else None,))
        check(z_values(state) == [FRONT_Z[1][0], BACK_Z[0]], "frame 1's samples sit at Z %r and %r (%r)"
              % (FRONT_Z[1][0], BACK_Z[0], z_values(state)))
        panel = None
        status = named_visible(QLabel, "DeepSampleStatus")
        if status is not None:
            panel = hold(ancestor_of_class(status, "NodeSettingsPanel"))
        require(panel is not None, "the DeepSample's settings panel is open")
        widget_shot(panel, "m32-deep-sample-panel")

        py_viewer.seek(2)
        ok = yield ("until", lambda: z_values(table_state()) == [FRONT_Z[2][0], BACK_Z[0]], POLL_TIMEOUT_S)
        check(ok, "stepping to frame 2 moves the front sample to Z %r (%r)" % (FRONT_Z[2][0], z_values(table_state())))
        py_viewer.seek(1)
        ok = yield ("until", lambda: z_values(table_state()) == [FRONT_Z[1][0], BACK_Z[0]], POLL_TIMEOUT_S)
        check(ok, "stepping back to frame 1 restores Z %r" % (FRONT_Z[1][0],))

        yield ("sleep", RENDER_MS)
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        check(choose_view(), "the viewer's View menu is set to " + VIEW_NAME)
        yield ("sleep", RENDER_MS)
        gl = visible_of("ViewerGL")[0] if visible_of("ViewerGL") else None
        require(gl is not None, "the viewer is visible")
        hold(gl)
        span = red_span(gl)
        require(span is not None, "the deep image is on screen")
        sx0, sy0, sx1, sy1 = span
        units_x, units_y = fw / float(sx1 - sx0), fh / float(sy1 - sy0)
        report("NOTE frame %r on screen at %r: %.3f x %.3f canonical units per pixel" % ((fw, fh), span, units_x, units_y))

        def to_screen(p):
            return QPointF(sx0 + (p[0] - rod.x1) / units_x, sy1 - (p[1] - rod.y1) / units_y)

        def position():
            p = sample.getParam("position")
            return p.getValue(0), p.getValue(1)

        send_mouse(gl, QEvent.MouseMove, to_screen(left), Qt.NoButton, Qt.NoButton)
        yield ("sleep", SETTLE_MS)
        texts = info_texts()
        report("NOTE info bar over the deep image: %r" % (texts,))
        check(not any(t.startswith("deep:") for t in texts), "the info bar shows no deep label (%r)" % (texts,))
        widget_shot(gl, "m32-deep-sample-viewer")

        start = to_screen(position())
        end = to_screen(right)
        drag(gl, start, end)
        yield ("sleep", SETTLE_MS)
        moved = position()
        report("NOTE dragged Position %r -> %r, wanted %r" % (left, moved, right))
        check(abs(moved[0] - right[0]) <= TOL_PX * units_x and abs(moved[1] - right[1]) <= TOL_PX * units_y,
              "dragging the Position handle moves the knob to the pen (%r, wanted %r)" % (moved, right))
        ok = yield ("until", table_shows(sample, "1 sample"), POLL_TIMEOUT_S)
        check(ok, "the table follows the dragged handle to one sample (%r)" % (table_state(),))
        widget_shot(panel, "m32-deep-sample-dragged")

        button = picker_button(panel)
        require(button is not None, "the Position knob has a picker button")
        button.click()
        QApplication.processEvents()
        check(button.isChecked(), "the picker button is on")
        pick = (rod.x1 + 0.2 * fw, rod.y1 + 0.3 * fh)
        win.activateWindow()
        ctrl_click(gl, to_screen(pick))
        yield ("sleep", SETTLE_MS)
        picked = position()
        report("NOTE picked Position %r, wanted %r" % (picked, pick))
        check(abs(picked[0] - pick[0]) <= TOL_PX * units_x and abs(picked[1] - pick[1]) <= TOL_PX * units_y,
              "Ctrl+click with the picker on puts Position under the pointer (%r, wanted %r)" % (picked, pick))
        ok = yield ("until", table_shows(sample, "2 samples"), POLL_TIMEOUT_S)
        check(ok, "the table follows the pick to two samples (%r)" % (table_state(),))
        widget_shot(panel, "m32-deep-sample-picked")
        gt.shot("m32-deep-sample-window.png")
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
