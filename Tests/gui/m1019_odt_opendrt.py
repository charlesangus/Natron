"""ODT OpenDRT from the nodes menu, its Umbra look, and the node as the Viewer Process.

A Constant (0.30, 0.18, 0.08) feeds an ODT OpenDRT created by triggering its entry in the nodes
menu's Color/Transform submenu; this reference node is what point picks read. A second ODT OpenDRT
sits inside the group New Viewer Process makes, between its ViewerProcessInput and its Output, and
the viewer shows the Constant through it. Sections:
  - menu: Color/Transform lists "ODT OpenDRT" once, with an icon;
  - umbra: picking Umbra in Look Preset writes the look's controls (Contrast 1.8, Toe 0.001,
    Offset 0.015, Creative White D50, Contrast Low on) and Current Look reads "Umbra";
  - display encoded: with Process Output set to Display Encoded, the mean of a 129x65 block at the
    viewer centre equals the reference node's code values, read by a Ctrl point pick, within
    MEAN_CODE_TOLERANCE of an 8-bit code;
  - overlay: Tonescale Overlay on brightens a run of rows in one viewer column; around the
    brightest row the column matches the reference node's, drawn through the same viewer with the
    process node disabled, within OVERLAY_CODE_TOLERANCE;
  - drag: on a brighter Constant, dragging the Contrast slider in the process node's panel changes
    the knob, and the viewer repaints within POLL_TIMEOUT_S.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m1019_odt_opendrt.py [natron-binary]
Screenshots (m1019-*.png) and results.txt go to $NATRON_GUI_TEST_OUT.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
RENDER_MS = 1500
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 280
KNOB_TOL = 1e-6

BLOCK_HALF_WIDTH = 64
BLOCK_HALF_HEIGHT = 32
MEAN_TOLERANCE = 0.05
MEAN_CODE_TOLERANCE = 1.5
# The curve's pixels dither by a code, and the line's edge moves with the GPU's ulps.
OVERLAY_CODE_TOLERANCE = 8.0
OVERLAY_ROW_SLACK = 3
OVERLAY_MIN_LIFT = 30.0
OVERLAY_COLUMN = 0.3
REPAINT_MIN_CHANGE = 2.0
SLIDER_ROW_SLACK_PX = 12
DRAG_STEPS = 12
DRAG_STEP_MS = 30

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
MENU_PATH = ["Color", "Transform"]
PLUGIN_ID = "ODTOpenDRT"
LABEL = "ODT OpenDRT"
UMBRA = "look6"
UMBRA_VALUES = {"contrast": 1.8, "toe": 0.001, "offset": 0.015}
SOURCE = (0.30, 0.18, 0.08)
# SOURCE sits near the tonescale's middle-grey pivot, where Contrast barely moves the picture.
DRAG_SOURCE = (1.5, 0.9, 0.4)

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QTabWidget, QWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    held = {}

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def submenu_named(menu, grouping):
        for a in menu.actions():
            if owned(a) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                return gt.menu_of(a)
        return None

    def menu_at(path):
        menu = NatronGui.natron.nodesMenu()
        for grouping in path:
            if menu is None:
                return None
            menu = submenu_named(menu, grouping)
        return menu

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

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

    def nodes_of(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has %s" % (node.getScriptName(), name))
        return p

    def option(node, name):
        p = param(node, name)
        return p.getOption(p.get())

    def send_mouse(widget, etype, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(widget, QMouseEvent(etype, QPointF(pos), widget.mapToGlobal(QPointF(pos)), button, buttons, modifiers))
        QApplication.processEvents()

    def point_pick(widget, pos):
        # Ctrl alone picks one point; Alt would make the pick a rectangle.
        mods = Qt.ControlModifier
        send_mouse(widget, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton, mods)
        send_mouse(widget, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, mods)
        send_mouse(widget, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, mods)

    def strip_tags(text):
        return re.sub(r"<[^>]*>", "", text).replace("&nbsp;", " ").strip()

    def info_rgba():
        bars = visible_of("InfoViewerWidget")
        if not bars:
            return None
        for w in QApplication.allWidgets():
            try:
                if gt.class_name(w) != "Label" or not w.isVisible() or ancestor_of_class(w, "InfoViewerWidget") is not bars[0]:
                    continue
                text = w.text()
            except RuntimeError:
                continue
            if "d93232" in text:
                try:
                    return [float(n) for n in re.findall(r"-?\d+\.\d+|-?\d+", strip_tags(text))]
                except ValueError:
                    return None
        return None

    def stable_pick(gl, pos, label, stale=None):
        """Picks at pos until two readouts in a row agree, so the render under the pick has landed.
        Readouts equal to stale, what the viewer showed before the switch, are not taken."""
        last = None
        for _ in range(int(POLL_TIMEOUT_S * 1000 / RENDER_MS)):
            yield ("sleep", RENDER_MS)
            point_pick(gl, pos)
            yield ("sleep", SETTLE_MS)
            rgba = info_rgba()
            if rgba is not None and stale is not None and len(rgba) >= 3 and all(abs(rgba[i] - stale[i]) < 1e-4 for i in range(3)):
                rgba = None
            if rgba is not None and len(rgba) >= 3 and last is not None and rgba[:3] == last[:3]:
                report("NOTE %s picked %r" % (label, rgba))
                return rgba[:3]
            last = rgba
        report("NOTE %s picked %r, never stable" % (label, last))
        return None

    def grab():
        QApplication.processEvents()
        return QGuiApplication.primaryScreen().grabWindow(0).toImage()

    def centre_block_mean(gl):
        # The 8-bit viewer dithers each row from a random start, so a pixel of a constant, and even
        # one row's mean, moves by a fraction of a code value from render to render. The mean over a
        # block stays within a hundredth of one.
        centre = gl.mapToGlobal(gl.rect().center())
        image = grab()
        total = [0, 0, 0]
        count = 0
        for dy in range(-BLOCK_HALF_HEIGHT, BLOCK_HALF_HEIGHT + 1):
            for dx in range(-BLOCK_HALF_WIDTH, BLOCK_HALF_WIDTH + 1):
                c = image.pixelColor(centre.x() + dx, centre.y() + dy)
                total[0] += c.red()
                total[1] += c.green()
                total[2] += c.blue()
                count += 1
        return tuple(round(t / float(count), 3) for t in total)

    def column(gl, x):
        origin = gl.mapToGlobal(QPoint(0, 0))
        image = grab()
        out = []
        for y in range(gl.height()):
            c = image.pixelColor(origin.x() + x, origin.y() + y)
            out.append((c.red(), c.green(), c.blue()))
        return out

    def settled_column(gl, x):
        """Waits until two grabs of column x in a row agree within a dithered code and returns the last."""
        last = None
        for _ in range(int(POLL_TIMEOUT_S * 1000 / RENDER_MS)):
            yield ("sleep", RENDER_MS)
            now = column(gl, x)
            if last is not None and max(difference(a, b) for a, b in zip(now, last)) <= 1:
                return now
            last = now
        return last

    def difference(a, b):
        if a is None or b is None:
            return -1.0
        return max(abs(x - y) for x, y in zip(a, b))

    def settled_mean(gl):
        """Waits until two block means in a row agree and returns the last."""
        last = None
        for _ in range(int(POLL_TIMEOUT_S * 1000 / RENDER_MS)):
            yield ("sleep", RENDER_MS)
            now = centre_block_mean(gl)
            if last is not None and 0.0 <= difference(now, last) < MEAN_TOLERANCE:
                return now
            last = now
        return last

    def show_on_viewer(viewer, node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
        QApplication.processEvents()

    def create_from_menu(menu):
        entries = [a for a in menu.actions() if owned(a) and a.property(PROP_ID) == PLUGIN_ID]
        require(len(entries) == 1, "Color/Transform lists %s once (got %d)" % (PLUGIN_ID, len(entries)))
        action = entries[0]
        check(action.text().replace("&", "") == LABEL, "the entry reads %r (got %r)" % (LABEL, action.text()))
        check(not action.icon().isNull(), "the %s entry has an icon" % LABEL)
        before = len(nodes_of(PLUGIN_ID))
        action.trigger()
        ok = yield ("until", lambda: len(nodes_of(PLUGIN_ID)) > before, POLL_TIMEOUT_S)
        require(ok, "triggering the %s entry creates the node" % LABEL)
        node = nodes_of(PLUGIN_ID)[-1]
        gt.close_all_panels()
        return node

    def apply_umbra(node):
        param(node, "lookPreset").set(UMBRA)
        QApplication.processEvents()

    def check_umbra(node):
        name = node.getScriptName()
        check(option(node, "lookPreset") == UMBRA, "%s's Look Preset reads Umbra (got %r)" % (name, option(node, "lookPreset")))
        for knob, want in UMBRA_VALUES.items():
            got = param(node, knob).get()
            check(abs(got - want) <= KNOB_TOL, "Umbra sets %s's %s to %g (got %r)" % (name, knob, want, got))
        check(option(node, "creativeWhite") == "_cwp5", "Umbra sets Creative White to D50 (got %r)" % option(node, "creativeWhite"))
        check(bool(param(node, "enableContrastLow").get()), "Umbra turns Contrast Low on")
        check(not param(node, "enableContrastHigh").get(), "Umbra leaves Contrast High off")
        look = param(node, "currentLook").get()
        check(look == "Umbra", "Current Look reads 'Umbra' (got %r)" % look)

    def process_groups():
        out = []
        for node in app.getChildren():
            if node.getPluginID() != "Group":
                continue
            if any(c.getPluginID() == "ViewerProcessInput" for c in node.getChildren()):
                out.append(node)
        return out

    def opendrt_panel():
        """The open panel with OpenDRT's Tonescale tab; only the process node's panel is open."""
        for p in gt.widgets_of("NodeSettingsPanel"):
            try:
                if p.isVisible() and tonescale_tabs(p) is not None:
                    return p
            except RuntimeError:
                continue
        return None

    def tonescale_tabs(panel):
        for tabs in panel.findChildren(QTabWidget):
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == "Tonescale":
                    return (tabs, i)
        return None

    def slider_of(panel, label_text):
        """The visible slider on the row of the knob's label."""
        sliders = [w for w in panel.findChildren(QWidget) if gt.class_name(w) == "ScaleSliderQWidget" and w.isVisible()]
        labels = [w for w in panel.findChildren(QLabel) if w.isVisible() and strip_tags(str(w.text())).rstrip(":").strip() == label_text]
        best = None
        for label in labels:
            y = label.mapToGlobal(label.rect().center()).y()
            for s in sliders:
                gap = abs(s.mapToGlobal(s.rect().center()).y() - y)
                if gap <= SLIDER_ROW_SLACK_PX and (best is None or gap < best[0]):
                    best = (gap, s)
        return best[1] if best is not None else None

    def drag(slider, start, end):
        y = slider.height() / 2.0
        send_mouse(slider, QEvent.MouseButtonPress, QPointF(start, y), Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            x = start + (end - start) * i / float(DRAG_STEPS)
            send_mouse(slider, QEvent.MouseMove, QPointF(x, y), Qt.NoButton, Qt.LeftButton)
            yield ("sleep", DRAG_STEP_MS)
        send_mouse(slider, QEvent.MouseButtonRelease, QPointF(end, y), Qt.LeftButton, Qt.NoButton)

    app = None

    def steps():
        global app
        ok = yield ("until", lambda: bool(gui_widgets()), STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        app = NatronGui.natron.getGuiInstance(0)
        require(app is not None, "natron.getGuiInstance(0) returns the main window's app")
        gt.close_all_panels()
        require(PLUGIN_ID in set(NatronGui.natron.getPluginIDs()), "ODT OpenDRT is registered")

        gt.section("menu")
        menu = menu_at(MENU_PATH)
        require(menu is not None, "the nodes menu has a Color/Transform submenu")
        reference = yield from create_from_menu(menu)
        held["reference"] = reference
        check(option(reference, "lookPreset") == "look0", "Look Preset starts on Standard")
        check(param(reference, "currentLook").get() == "Standard", "Current Look starts as 'Standard'")

        gt.section("umbra")
        apply_umbra(reference)
        yield ("sleep", SETTLE_MS)
        check_umbra(reference)

        gt.section("viewer process")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        constant = app.createNode("Constant", -1, None, props)
        require(constant is not None, "create Constant", gt.plugin_problem("Constant"))
        held["constant"] = constant
        param(constant, "color").set(SOURCE[0], SOURCE[1], SOURCE[2], 1.0)
        # Creating a node from the menu wires it to the selected node, so clear any such link first.
        reference.disconnectInput(0)
        require(reference.connectInput(0, constant), "the Constant feeds the reference ODT OpenDRT")

        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer", -1, None, props)
        require(viewer is not None, "a Viewer node exists")
        held["viewer"] = viewer
        ok = yield ("until", gt.viewer_up, 60.0)
        require(ok, "the viewer is up")
        gt.close_all_panels()
        show_on_viewer(viewer, constant)
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python wrapper")
        py_viewer.setAInput(0)
        py_viewer = None

        new_process = param(viewer, "newViewerProcess")
        new_process.trigger()
        new_process = None
        yield ("sleep", SETTLE_MS)
        groups = process_groups()
        require(len(groups) == 1, "New Viewer Process makes one group holding a ViewerProcessInput (%d)" % len(groups))
        group = groups[0]
        groups = None
        held["group"] = group
        check(option(viewer, "viewerProcess") == group.getScriptName(), "New Viewer Process selects its group")
        check(bool(param(viewer, "enableViewerProcess").get()), "New Viewer Process enables the process")
        vpi = [c for c in group.getChildren() if c.getPluginID() == "ViewerProcessInput"]
        outputs = [c for c in group.getChildren() if c.getPluginID() == "Output"]
        require(len(vpi) == 1 and len(outputs) == 1, "the group has one ViewerProcessInput and one Output")
        gt.close_all_panels()
        opened = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        process = app.createNode(PLUGIN_ID, -1, group, opened)
        require(process is not None, "create ODT OpenDRT inside the Viewer Process group", gt.plugin_problem(PLUGIN_ID))
        held["process"] = process
        process.disconnectInput(0)
        require(process.connectInput(0, vpi[0]), "the process ODT OpenDRT reads the ViewerProcessInput")
        outputs[0].disconnectInput(0)
        require(outputs[0].connectInput(0, process), "the Output reads the process ODT OpenDRT")
        vpi = None
        outputs = None
        apply_umbra(process)
        yield ("sleep", SETTLE_MS)
        check_umbra(process)

        gl = viewer_gl()
        require(gl is not None, "the viewer is visible")
        centre = QPointF(gl.width() / 2.0, gl.height() / 2.0)

        gt.section("display encoded")
        output_mode = param(viewer, "processOutput")
        check(output_mode.getOption(output_mode.get()) == "sceneLinear", "Process Output starts on Scene Linear")
        linear_mean = yield from settled_mean(gl)
        report("NOTE Scene Linear block mean %r" % (linear_mean,))
        output_mode.set("displayEncoded")
        check(output_mode.getOption(output_mode.get()) == "displayEncoded", "Process Output reads Display Encoded once set")
        output_mode = None
        changed = yield ("until", lambda: difference(centre_block_mean(gl), linear_mean) > REPAINT_MIN_CHANGE, POLL_TIMEOUT_S)
        check(changed, "Display Encoded changes the drawn picture")
        encoded_mean = yield from settled_mean(gl)
        gt.shot("m1019-display-encoded.png")

        show_on_viewer(viewer, reference)
        codes = yield from stable_pick(gl, centre, "reference ODT OpenDRT, Umbra, Rec.1886", SOURCE)
        require(codes is not None, "a Ctrl point pick reads the reference ODT OpenDRT")
        want = tuple(c * 255.0 for c in codes)
        report("NOTE Display Encoded block mean %r, reference codes x255 %r" % (encoded_mean, want))
        check(0.0 <= difference(encoded_mean, want) <= MEAN_CODE_TOLERANCE,
              "the Display Encoded viewer shows the node's code values within %g of a code (mean %r, want %r)"
              % (MEAN_CODE_TOLERANCE, encoded_mean, tuple(round(v, 3) for v in want)))

        gt.section("overlay")
        show_on_viewer(viewer, constant)
        yield from settled_mean(gl)
        x = int(gl.width() * OVERLAY_COLUMN)
        plain = column(gl, x)
        param(process, "tonescaleOverlay").set(True)
        param(reference, "tonescaleOverlay").set(True)

        def lifted():
            now = column(gl, x)
            return max(sum(now[y]) - sum(plain[y]) for y in range(len(plain))) / 3.0 > OVERLAY_MIN_LIFT

        drawn = yield ("until", lifted, POLL_TIMEOUT_S)
        curve = yield from settled_column(gl, x)
        gt.shot("m1019-overlay.png")
        lift = [(sum(curve[y]) - sum(plain[y])) / 3.0 for y in range(len(plain))]
        row = max(range(len(lift)), key=lambda y: lift[y])
        check(drawn and lift[row] > OVERLAY_MIN_LIFT,
              "Tonescale Overlay draws the curve across column %d (largest lift %.1f codes at row %d)" % (x, lift[row], row))
        # A point pick reads one texel, but the zoomed-out viewer filters the thin curve across
        # neighbouring texels. The reference is drawn through the same viewer instead: with the
        # process node disabled, the group passes the reference's codes through unchanged.
        # The node is disabled before the switch, as the input switch is what makes the viewer
        # render again.
        bypass = param(process, "disableNode")
        bypass.setValue(True)
        show_on_viewer(viewer, reference)
        expected = yield from settled_column(gl, x)
        gt.shot("m1019-overlay-reference.png")
        bypass.setValue(False)
        bypass = None
        ref_lift = [(sum(expected[y]) - sum(plain[y])) / 3.0 for y in range(len(plain))]
        ref_row = max(range(len(ref_lift)), key=lambda y: ref_lift[y])
        check(abs(ref_row - row) <= OVERLAY_ROW_SLACK,
              "the process draws the curve on the reference's row in column %d (row %d, reference %d)" % (x, row, ref_row))
        rows = range(max(0, row - OVERLAY_ROW_SLACK), min(len(curve), row + OVERLAY_ROW_SLACK + 1))
        worst = max(difference(curve[y], expected[y]) for y in rows)
        check(worst <= OVERLAY_CODE_TOLERANCE,
              "the on-curve viewer pixels match the reference's overlay within %g codes (worst %g; at row %d %r, want %r)"
              % (OVERLAY_CODE_TOLERANCE, worst, row, curve[row], expected[row]))
        plain = None
        curve = None
        expected = None

        gt.section("drag")
        param(process, "tonescaleOverlay").set(False)
        param(reference, "tonescaleOverlay").set(False)
        param(constant, "color").set(DRAG_SOURCE[0], DRAG_SOURCE[1], DRAG_SOURCE[2], 1.0)
        show_on_viewer(viewer, constant)
        before = yield from settled_mean(gl)
        panel = opendrt_panel()
        require(panel is not None, "the process ODT OpenDRT's panel is open")
        tabs = tonescale_tabs(panel)
        tabs[0].setCurrentIndex(tabs[1])
        tabs = None
        yield ("sleep", SETTLE_MS)
        slider = slider_of(panel, "Contrast")
        require(slider is not None, "the Tonescale tab shows the Contrast slider")
        contrast = param(process, "contrast")
        start_value = contrast.get()
        # The slider's wrapper dies with the panel's, so the panel is held until the drag ends.
        # The press jumps to the value under it and the moves add to it, so dragging down from the
        # Umbra value's end of the track lowers Contrast by most of its range.
        yield from drag(slider, slider.width() * 0.9, slider.width() * 0.05)
        slider = None
        panel = None
        dragged_value = contrast.get()
        contrast = None
        check(abs(dragged_value - start_value) > 0.3,
              "dragging the Contrast slider changes Contrast (%.4f to %.4f)" % (start_value, dragged_value))
        repainted = yield ("until", lambda: difference(centre_block_mean(gl), before) > REPAINT_MIN_CHANGE, POLL_TIMEOUT_S)
        after = centre_block_mean(gl)
        gt.shot("m1019-drag.png")
        check(repainted, "the viewer repaints after the drag within %g s (before %r, after %r)" % (POLL_TIMEOUT_S, before, after))

        gl = None
        reference = constant = viewer = group = process = None
        held.clear()
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
