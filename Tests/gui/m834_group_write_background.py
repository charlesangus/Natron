"""A Write inside a Group renders in the background. A green Constant feeds a Group whose only
content is its Input and a Write of 5 frames; the Write's panel, opened from the group's own graph,
starts a background render, and the 5 frames come out green with no log line naming the Write as
missing. A second section renders a Write at the project root the same way as the control.

Screenshots: m834-grouped-done.png and m834-root-done.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m834_group_write_background.py
"""
import glob
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
RENDER_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
FRAMES = 5
GREEN = (0.1, 0.8, 0.1)
UNRESOLVED_MESSAGES = ("does not belong to the project file", "is not an output node")

try:
    from PySide6.QtCore import QMetaObject, QTimer
    from PySide6.QtGui import QImage
    from PySide6.QtWidgets import QApplication, QCheckBox, QDialogButtonBox, QLabel, QLineEdit, QWidget

    import NatronEngine
    import guitest as gt
    from guitest import check, report, require

    OUT_DIR = os.path.join(gt.OUT, "m834")
    state = {}

    def section_dir(name):
        return os.path.join(OUT_DIR, name)

    def frames_written(name):
        return sorted(glob.glob(os.path.join(section_dir(name), "frame.*.png")))

    def complete_frames(name):
        """Frames that load as images: a file the render is still writing does not."""
        return [p for p in frames_written(name) if not QImage(p).isNull()]

    def dominant(path):
        image = QImage(path)
        if image.isNull():
            return None
        c = image.pixelColor(image.width() // 2, image.height() // 2)
        rgb = (c.red(), c.green(), c.blue())
        order = sorted(range(3), key=lambda i: -rgb[i])
        if rgb[order[0]] - rgb[order[1]] < 60:
            return None
        return ("red", "green", "blue")[order[0]]

    def unresolved_writer_lines():
        """natron.log lines in which a render process reports it could not resolve its Write."""
        path = os.path.join(gt.OUT, "natron.log")
        if not os.path.isfile(path):
            return []
        with open(path, errors="replace") as f:
            return [l.strip() for l in f if any(m in l for m in UNRESOLVED_MESSAGES)]

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def knob_widget(panel, script_name, widget_class):
        """The visible widget_class widget of the knob script_name on panel, found by the knob's
        script name in its tooltip."""
        if panel is None:
            return None
        tag = "<b>%s</b>" % script_name
        for w in panel.findChildren(QWidget):
            try:
                if gt.class_name(w) == widget_class and w.isVisible() and tag in w.toolTip():
                    return w
            except RuntimeError:
                continue
        return None

    def running_task():
        """True while the Progress panel shows a task that can still be paused, that is, a running one.
        The panel's wrapper is kept: the button's wrapper is marked deleted once it is collected."""
        for panel in gt.widgets_of("ProgressPanel"):
            state.setdefault("progress_panels", {})[id(panel)] = panel
            for w in panel.findChildren(QWidget):
                try:
                    if (gt.class_name(w) in ("Button", "QPushButton") and w.isEnabled()
                            and "Pause the task" in w.toolTip()):
                        return True
                except RuntimeError:
                    continue
        return False

    def drive_render_dialog(seen):
        """Accepts the RenderDialog with "Render in background" checked."""
        timer = QTimer()
        timer.setInterval(100)

        def poll():
            dialogs = [d for d in gt.widgets_of("RenderDialog") if d.isVisible()]
            if not dialogs:
                return
            timer.stop()
            dialog = dialogs[0]
            seen["dialog"] = True
            for box in dialog.findChildren(QCheckBox):
                if "background" in box.text().lower():
                    box.setChecked(True)
                    seen["background"] = True
            boxes = [b for b in dialog.findChildren(QDialogButtonBox) if b.isVisible()]
            if boxes and boxes[0].button(QDialogButtonBox.Ok) is not None:
                boxes[0].button(QDialogButtonBox.Ok).click()
            else:
                dialog.reject()

        timer.timeout.connect(poll)
        timer.start()
        state["driver"] = timer
        return timer

    def create(plugin_id, x, y, group=None):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, group, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def make_write(name, group, x, y):
        os.makedirs(section_dir(name), exist_ok=True)
        for stale in frames_written(name):
            os.remove(stale)
        write = app.createWriter(os.path.join(section_dir(name), "frame.####.png"), group)
        require(write is not None, "create the %s Write" % name)
        write.setPosition(x, y)
        write.getParam("frameRange").setValue(2)
        write.getParam("firstFrame").setValue(1)
        write.getParam("lastFrame").setValue(FRAMES)
        return write

    def build_constant():
        gt.section("setup")
        constant = create("Constant", 200, 100)
        constant.getParam("color").set(GREEN[0], GREEN[1], GREEN[2], 1.0)
        state["constant"] = constant
        yield ("sleep", 300)

    def open_panel(write, graphs):
        """Opens write's settings panel from graphs, the node graphs its selection is shown in."""
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(write, True)
        for graph in graphs:
            QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(write) is not None, POLL_TIMEOUT_S)
        require(ok, "open the Write's settings panel")

    def render_in_background(name, write):
        panel = panel_of(write)
        found = yield ("until", lambda: knob_widget(panel, "startRender", "QPushButton") is not None, POLL_TIMEOUT_S)
        require(found, "found the %s Write panel's Render button" % name)
        before = len(unresolved_writer_lines())
        seen = {}
        driver = drive_render_dialog(seen)
        knob_widget(panel, "startRender", "QPushButton").click()
        driver.stop()
        check(seen.get("dialog", False), "%s: the Render button opened the Render dialog" % name)
        check(seen.get("background", False), "%s: the dialog's background box was checked" % name)
        check(QApplication.activeModalWidget() is None, "%s: a background render leaves the interface usable" % name)

        ok = yield ("until", lambda: len(complete_frames(name)) == FRAMES, RENDER_TIMEOUT_S)
        check(ok, "%s: the background render wrote every frame (%d of %d)" % (name, len(complete_frames(name)), FRAMES))
        done = yield ("until", lambda: not running_task(), POLL_TIMEOUT_S)
        check(done, "%s: the Progress panel task finished" % name)
        yield ("sleep", 500)
        colours = [(os.path.basename(p), dominant(p)) for p in frames_written(name)]
        report("NOTE %s frame colours: %r" % (name, colours))
        check(len(colours) == FRAMES and all(c == "green" for _, c in colours),
              "%s: every frame has the Constant's colour, green (%r)" % (name, colours))
        unresolved = unresolved_writer_lines()[before:]
        check(not unresolved, "%s: no log line names the Write as missing (%r)" % (name, unresolved))
        check(QApplication.activeModalWidget() is None, "%s: no error dialog is open" % name)

    def grouped_section():
        gt.section("grouped write")
        group = create("Group", 200, 250)
        group_in = next((n for n in group.getChildren() if n.getPluginID() == "Input"), None)
        require(group_in is not None, "the group has its built-in Input")
        write = make_write("grouped", group, 0, 200)
        require(write.connectInput(0, group_in), "connect the group's Input to the Write")
        require(group.connectInput(0, state["constant"]), "connect the Constant to the Group")
        report("NOTE the grouped Write is %s.%s" % (group.getScriptName(), write.getScriptName()))
        yield ("sleep", 300)
        # The Write's selection is shown in its group's graph, not the root one, so every graph is asked.
        yield from open_panel(write, gt.widgets_of("NodeGraph"))
        yield from render_in_background("grouped", write)
        gt.shot("m834-grouped-done.png")

    def root_section():
        gt.section("root write (control)")
        write = make_write("root", None, 200, 400)
        require(write.connectInput(0, state["constant"]), "connect the Constant to the root Write")
        yield ("sleep", 300)
        graphs = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        require(bool(graphs), "found the root node graph")
        yield from open_panel(write, graphs[:1])
        yield from render_in_background("root", write)
        gt.shot("m834-root-done.png")

    def steps():
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "viewer widget is up")
        yield from build_constant()
        yield from grouped_section()
        yield from root_section()

    if app.getNode("Viewer1") is None:
        app.createNode("Viewer")
    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
