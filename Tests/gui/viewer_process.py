"""GUI check of the viewer's Viewer Process menu.

A Constant (0.18 grey) on viewer input A and a brighter Constant on input B. The viewer top
toolbar's Viewer Process menu makes a "New Viewer Process" group, which the viewer then shows its
inputs through; a Grade inside the group, between its ViewerProcessInput and its Output, multiplies
by 4. Then:
  - the drawn pixel at the centre gets brighter, while a Ctrl+Alt point pick there still reads the
    input's 0.18, marked as read before the Viewer Process;
  - with an A/B wipe each side is drawn through the process with its own input, so the two sides
    differ;
  - Display Encoded, toggled in the menu, changes the drawn pixel and the viewer's Process Output;
  - the viewer's top toolbar, Viewer Process button included, fits inside a 1920 px wide window, or
    folds the button into its overflow menu.

Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots (viewer-process-*.png) and
results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 400
RENDER_MS = 1500
POLL_TIMEOUT_S = 20.0
TOL = 2e-3
SCREEN_WIDTH = 1920
GREY = 0.18
BRIGHT = 0.6
GRADE_MULTIPLY = 4.0
NEW_PROCESS = "New Viewer Process"
DISPLAY_ENCODED = "Display Encoded"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMenu, QToolButton

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def visible_of(name):
        return [w for w in gt.widgets_of(name) if w.isVisible()]

    def ancestor_of_class(widget, name):
        while widget is not None:
            if gt.class_name(widget) == name:
                return widget
            widget = widget.parentWidget()
        return None

    def viewer_gl():
        found = visible_of("ViewerGL")
        return found[0] if found else None

    def process_button():
        """The Viewer Process button: the viewer toolbar's tool button whose menu offers NEW_PROCESS.

        The button is hidden while the toolbar folds it into its overflow menu, so visibility is not required."""
        for w in QApplication.allWidgets():
            try:
                if not isinstance(w, QToolButton) or w.menu() is None:
                    continue
                if ancestor_of_class(w, "ViewerTab") is None:
                    continue
                menu = w.menu()
                menu.aboutToShow.emit()
                if any(a.text() == NEW_PROCESS for a in menu.actions()):
                    return w
            except RuntimeError:
                continue
        return None

    def menu_action(button, text):
        menu = button.menu()
        menu.aboutToShow.emit()
        for a in menu.actions():
            if a.text() == text:
                return a
        return None

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), widget.mapToGlobal(QPointF(pos)), button, buttons, modifiers))
        QApplication.processEvents()

    def point_pick(widget, pos):
        mods = Qt.ControlModifier | Qt.AltModifier
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, mods)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, mods)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, mods)

    def strip_tags(text):
        return re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ").strip()

    def info_labels():
        bars = visible_of("InfoViewerWidget")
        if not bars:
            return []
        out = []
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) == "Label" and w.isVisible() and ancestor_of_class(w, "InfoViewerWidget") is bars[0]:
                    out.append(w.text())
            except RuntimeError:
                continue
        return out

    def info_rgba():
        for text in info_labels():
            if "d93232" in text:
                nums = re.findall(r"-?\d+\.\d+|-?\d+", strip_tags(text))
                try:
                    return [float(n) for n in nums]
                except ValueError:
                    return None
        return None

    def info_source():
        for text in info_labels():
            t = strip_tags(text)
            if t.startswith("in") or t.startswith("out"):
                return t
        return None

    def screen_colour(widget, pos):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        c = image.pixelColor(origin.x() + int(pos.x()), origin.y() + int(pos.y()))
        return (c.red(), c.green(), c.blue())

    def brightness(c):
        return sum(c) / 3.0 if c is not None else -1.0

    def create(plugin_id, group=None):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, group, props) if group is not None else app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        return node

    def set_colour(node, value):
        param = node.getParam("color")
        require(param is not None, "%s has a colour parameter" % node.getScriptName())
        param.set(value, value, value, 1.0)

    def process_groups():
        out = []
        for node in app.getChildren():
            if node.getPluginID() != "Group":
                continue
            if any(c.getPluginID() == "ViewerProcessInput" for c in node.getChildren()):
                out.append(node)
        return out

    def settle(widget, pos, previous=None):
        """Waits for the drawn pixel at pos to stop changing and returns it."""
        last = previous
        for _ in range(int(POLL_TIMEOUT_S * 1000 / RENDER_MS)):
            yield ("sleep", RENDER_MS)
            now = screen_colour(widget, pos)
            if last is not None and now == last:
                return now
            last = now
        return last

    def steps():
        grey = create("Constant")
        set_colour(grey, GREY)
        bright = create("Constant")
        set_colour(bright, BRIGHT)
        viewer = app.getNode("Viewer1") or create("Viewer")
        require(viewer is not None, "a Viewer node exists")
        ok = yield ("until", gt.viewer_up, 60.0)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        require(viewer.connectInput(0, grey), "the Viewer shows the grey Constant on input A")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python wrapper")
        py_viewer.setAInput(0)
        yield ("sleep", RENDER_MS)

        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")
        centre = QPointF(gl.width() / 2.0, gl.height() / 2.0)
        plain = yield from settle(gl, centre)
        gt.shot("viewer-process-plain.png")

        gt.section("toolbar")
        button = process_button()
        require(button is not None, "the viewer toolbar has a Viewer Process button")
        tab = ancestor_of_class(button, "ViewerTab")
        if button.isVisible():
            right = button.mapTo(tab, QPoint(button.width(), 0)).x()
            check(tab.width() <= SCREEN_WIDTH and right <= tab.width(),
                  "the Viewer Process button fits in the viewer's %d px (right edge %d)" % (tab.width(), right))
            report("NOTE Viewer Process button %r, right edge %d of %d" % (button.text(), right, tab.width()))
        else:
            bar = ancestor_of_class(button, "OverflowBar")
            require(bar is not None, "the folded Viewer Process button belongs to an overflow bar")
            menu = bar.findChild(QMenu, "overflowMenu")
            require(menu is not None, "the overflow bar has its overflow menu")
            menu.aboutToShow.emit()
            folded = [a for a in menu.actions() if a.text() == "Viewer Process"]
            check(len(folded) == 1 and folded[0].menu() is not None,
                  "the folded Viewer Process button stays reachable in the overflow menu")
            report("NOTE Viewer Process button folded into the overflow menu at %d px" % tab.width())

        gt.section("new process")
        create_action = menu_action(button, NEW_PROCESS)
        require(create_action is not None, "the menu offers " + NEW_PROCESS)
        create_action.trigger()
        yield ("sleep", SETTLE_MS)
        groups = process_groups()
        require(len(groups) == 1, "New Viewer Process makes one group holding a ViewerProcessInput (%d)" % len(groups))
        group = groups[0]
        check(button.text() != "No Process", "the button names the process (%r)" % button.text())

        vpi = [c for c in group.getChildren() if c.getPluginID() == "ViewerProcessInput"][0]
        output = [c for c in group.getChildren() if c.getPluginID() == "Output"]
        require(len(output) == 1, "the group has an Output")
        grade = create("Grade", group)
        require(grade.getParam("multiply") is not None, "the Grade has a multiply parameter")
        grade.getParam("multiply").set(GRADE_MULTIPLY, GRADE_MULTIPLY, GRADE_MULTIPLY, 1.0)
        require(grade.connectInput(0, vpi), "the Grade reads the ViewerProcessInput")
        output[0].disconnectInput(0)
        require(output[0].connectInput(0, grade), "the Output reads the Grade")
        gt.close_all_panels()
        processed = yield from settle(gl, centre)
        gt.shot("viewer-process-graded.png")
        check(brightness(processed) > brightness(plain) + 10,
              "the drawn pixel gets brighter through the process (%r, plain %r)" % (processed, plain))

        point_pick(gl, centre)
        yield ("sleep", SETTLE_MS)
        rgba, source = info_rgba(), info_source()
        report("NOTE picked %r %r" % (rgba, source))
        check(rgba is not None and len(rgba) >= 3 and all(abs(rgba[i] - GREY) <= TOL for i in range(3)),
              "the picker reads the input's %.2f, before the process (got %r)" % (GREY, rgba))
        check(source is not None and "Viewer Process" in source,
              "the info bar says the pick is before the Viewer Process (%r)" % source)

        gt.section("wipe")
        require(viewer.connectInput(1, bright), "the bright Constant on input 1")
        py_viewer.setAInput(0)
        py_viewer.setBInput(1)
        py_viewer.setCompositingOperator(NatronEngine.Natron.ViewerCompositingOperatorEnum.eViewerCompositingOperatorWipeUnder)
        left = QPointF(gl.width() * 0.3, gl.height() / 2.0)
        rightPos = QPointF(gl.width() * 0.7, gl.height() / 2.0)
        yield ("sleep", RENDER_MS)
        a_side = yield from settle(gl, left)
        b_side = screen_colour(gl, rightPos)
        gt.shot("viewer-process-wipe.png")
        check(abs(brightness(a_side) - brightness(b_side)) > 10,
              "the two wipe sides differ, each through the process with its own input (%r, %r)" % (a_side, b_side))
        py_viewer.setCompositingOperator(NatronEngine.Natron.ViewerCompositingOperatorEnum.eViewerCompositingOperatorNone)
        yield ("sleep", RENDER_MS)

        gt.section("display encoded")
        # Off the centre, where the point pick left its marker drawn over the image.
        probe = QPointF(gl.width() / 2.0, gl.height() * 0.4)
        before = yield from settle(gl, probe)
        encoded = menu_action(button, DISPLAY_ENCODED)
        require(encoded is not None, "the menu offers " + DISPLAY_ENCODED)
        check(not encoded.isChecked(), "Display Encoded starts off")
        encoded.trigger()
        after = yield from settle(gl, probe, before)
        gt.shot("viewer-process-display-encoded.png")
        check(menu_action(button, DISPLAY_ENCODED).isChecked(), "Display Encoded is checked once toggled")
        check(after != before, "Display Encoded changes the drawn pixel (%r, before %r)" % (after, before))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
