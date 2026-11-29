"""USDVolume node (M346 - USDVolume Node): the node's panel with its grid rows, and a two-frame
OpenVDB sequence rendered through USDRender with Storm, Cycles and MoonRay.

Graph: USDRead of a generated stage (a camera and a dome light), and a USDVolume on the fixture
sequence Tests/fixtures/volume-sphere.####.vdb (frames 1 and 2: a sphere that moves from x = -0.625
to x = +0.625), into a USDMerge, USDRenderSettings (camera /World/Cam, 640x360, the renderer under
test) and USDRender, with Viewer1 on the USDRender.

Checks:
  - the panel shows the labels Density Grid, Density Field Name, Velocity Grid and Velocity Field
    Name; shot usd-volume-panel.png;
  - per renderer (one missing from the Default Renderer menu fails, as does one that is listed
    but writes no image):
    frames 1 and 2 are rendered through a Write to <renderer>-frame<N>-render.png; the volume's
    region (alpha for a transparent background, else colour difference from the border colour,
    as Cycles' opaque dome-lit frame needs) must cover at least 0.5% of the pixels, and its
    centre moves right by at least 3% of the width from frame 1 to frame 2. The viewer is shot once per renderer as usd-volume-<renderer>.png.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
SETTLE_MS = 700
VIEWER_SETTLE_MS = 2500
STARTUP_TIMEOUT_S = 60.0
RENDER_SIZE = (640, 360)
MIN_COVERAGE = 0.005
MIN_SHIFT = 0.03
BACKGROUND_TOLERANCE = 24
RENDERERS = [
    ("storm", "HdStormRendererPlugin", ("Storm",)),
    ("cycles", "HdCyclesPlugin", ("Cycles",)),
    ("moonray", "HdMoonrayRendererPlugin", ("MoonRay", "Moonray")),
]

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 2
)

def Xform "World"
{
    def Camera "Cam"
    {
        float focalLength = 50
        float horizontalAperture = 20.955
        float verticalAperture = 11.787
        float2 clippingRange = (0.1, 100)
        double3 xformOp:translate = (0, 0, 10)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def DomeLight "Fill"
    {
        float inputs:intensity = 1
    }
}
"""

try:
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QImage
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    from guitest import FIXTURES, OUT, check, close_all_panels, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    stage_path = os.path.join(OUT, "usd-volume-stage.usda")
    with open(stage_path, "w") as f:
        f.write(STAGE)
    sequence = os.path.join(FIXTURES, "volume-sphere.####.vdb")
    require(os.path.isfile(os.path.join(FIXTURES, "volume-sphere.0001.vdb")) and os.path.isfile(os.path.join(FIXTURES, "volume-sphere.0002.vdb")),
            "the two-frame volume fixtures exist")

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    volume = app.createNode("USDVolume")
    require(volume is not None, "create USDVolume", plugin_problem("USDVolume"))
    merge = app.createNode("USDMerge")
    require(merge is not None, "create USDMerge", plugin_problem("USDMerge"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    render = app.createNode("USDRender")
    require(render is not None, "create USDRender", plugin_problem("USDRender"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    volume.setPosition(200, 0)
    merge.setPosition(100, 100)
    settings.setPosition(100, 200)
    render.setPosition(100, 300)
    viewer.setPosition(300, 400)

    read.getParam("filename").setValue(stage_path)
    volume.getParam("file").setValue(sequence)
    require(merge.connectInput(0, read), "connect the USDMerge to the USDRead")
    require(merge.connectInput(1, volume), "connect the USDMerge to the USDVolume")
    require(settings.connectInput(0, merge), "connect the USDRenderSettings to the USDMerge")
    require(render.connectInput(0, settings), "connect the USDRender to the USDRenderSettings")

    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def options(param):
        return [str(o) for o in param.getOptions()]

    def choose(param, *wanted):
        ids = options(param)
        lowered = [i.lower() for i in ids]
        for w in wanted:
            if w.lower() in lowered:
                param.set(lowered.index(w.lower()))
                return True
        return False

    def param_named(node, *names):
        wanted = [n.lower() for n in names]
        for p in node.getParams():
            if str(p.getScriptName()).lower() in wanted:
                return p
        return None

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        return hold(guis[0]) if guis else None

    def graph_view():
        views = [v for v in widgets_of("NodeGraph") if v.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                return hold(panel)
        return None

    def labels_in(panel):
        found = []
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible():
                    found.append(w.text())
            except RuntimeError:
                continue
        return found

    def open_panel(node):
        """Steps that open node's settings panel on its own, retrying once; returns whether it opened."""
        from PySide6.QtCore import QMetaObject

        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            gui = main_gui()
            if gui is not None:
                gui.activateWindow()
                gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            gv = graph_view()
            if gv is not None:
                QMetaObject.invokeMethod(gv, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
            report("NOTE %s's settings panel did not open (attempt %d)" % (node.getScriptName(), attempt + 1))
        return False

    def set_size(size):
        app.addFormat("usdvolume %dx%d" % size)
        wanted = "%dx%d" % size
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "usdvolume" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = settings.getParam("NatronParamFormatSize")
        require(dims is not None, "the settings node has a format Size parameter")
        dims.set(size[0], size[1])

    def analyse(path):
        """(covered share, covered centre x as a share of the width) of the PNG at path, or None.

        A pixel is covered when it differs from the background. The background is the median
        colour of the image border. With a transparent background (border alpha below half) the
        test is alpha above 8; with an opaque one (a dome light fills the frame) it is a channel
        difference from the border colour above BACKGROUND_TOLERANCE.
        """
        image = QImage(path)
        if image.isNull():
            return None
        width = image.width()
        height = image.height()
        edge = []
        for x in range(0, width, 4):
            edge.append(image.pixelColor(x, 0))
            edge.append(image.pixelColor(x, height - 1))
        for y in range(0, height, 4):
            edge.append(image.pixelColor(0, y))
            edge.append(image.pixelColor(width - 1, y))

        def median(values):
            values = sorted(values)
            return values[len(values) // 2]

        bg = [median([c.red() for c in edge]), median([c.green() for c in edge]),
              median([c.blue() for c in edge]), median([c.alpha() for c in edge])]
        by_alpha = bg[3] < 128

        covered = 0
        total = 0
        sum_x = 0
        for y in range(0, height, 2):
            for x in range(0, width, 2):
                total += 1
                c = image.pixelColor(x, y)
                if by_alpha:
                    hit = c.alpha() > 8
                else:
                    hit = max(abs(c.red() - bg[0]), abs(c.green() - bg[1]), abs(c.blue() - bg[2]),
                              abs(c.alpha() - bg[3])) > BACKGROUND_TOLERANCE
                if hit:
                    covered += 1
                    sum_x += x
        if not covered:
            return 0.0, 0.0
        return covered / float(total), sum_x / float(covered) / width

    writer_state = {}

    def render_frame(name, frame):
        path = os.path.join(OUT, "%s-frame%d-render.png" % (name, frame))
        if os.path.exists(path):
            os.remove(path)
        if "writer" not in writer_state:
            writer_state["writer"] = app.createWriter(path)
            require(writer_state["writer"] is not None, "create a Write")
            writer_state["writer"].setPosition(300, 300)
            require(writer_state["writer"].connectInput(0, render), "connect the Write to the USDRender")
        writer = writer_state["writer"]
        writer.getParam("filename").setValue(path)
        app.renderBlocking(writer, frame, frame)
        if not os.path.isfile(path):
            for node in (render, settings, volume, writer):
                message = node.getPersistentMessage() or ""
                if message:
                    report("NOTE %s: %s" % (node.getScriptName(), message))
            return None
        report("SHOT " + path)
        return analyse(path)

    def show_and_shoot(name):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, render), "connect the Viewer to the USDRender")
        yield ("until", viewer_up, STARTUP_TIMEOUT_S)
        yield ("sleep", VIEWER_SETTLE_MS)
        for w in widgets_of("ViewerGL"):
            if w.isVisible():
                QTest.keyClick(w, Qt.Key_F)
                break
        yield ("sleep", SETTLE_MS)
        shot(name + ".png")

    def main():
        section("panel")
        yield ("sleep", SETTLE_MS)
        opened = yield from open_panel(volume)
        check(opened, "the USDVolume's settings panel opens")
        yield ("sleep", SETTLE_MS)
        wanted = ["%s %s" % (grid, part) for grid in ("Density", "Velocity") for part in ("Grid", "Field Name")]

        def shown_labels():
            panel = panel_of(volume)
            return [str(t).strip().rstrip(":").strip() for t in labels_in(panel)] if panel is not None else []

        # The rows are listed from the files on a worker, so they may reach the panel after it opens.
        yield ("until", lambda: all(w in shown_labels() for w in wanted), POLL_TIMEOUT_S)
        texts = shown_labels()
        report("NOTE panel labels: %r" % (texts,))
        for label in wanted:
            check(label in texts, "the panel shows the label %s" % label)
        shot("usd-volume-panel.png")
        close_all_panels()

        set_size(RENDER_SIZE)
        camera = settings.getParam("camera")
        require(camera is not None, "the settings node has a Camera parameter")
        ok = yield ("until", lambda: "/World/Cam" in options(camera), POLL_TIMEOUT_S)
        check(ok and choose(camera, "/World/Cam"), "the settings' Camera menu lists /World/Cam (%r)" % (options(camera),))
        renderer = settings.getParam("defaultRenderer")
        require(renderer is not None, "the settings node has a Default Renderer parameter")

        for name, renderer_id, labels in RENDERERS:
            section(name)
            if not choose(renderer, renderer_id):
                check(False, "%s is listed by the Default Renderer menu (%r)" % (name, options(renderer)))
                continue
            samples = param_named(settings, name + "Samples", name + "PixelSamples")
            if samples is not None:
                samples.set(16)
            yield ("sleep", SETTLE_MS)
            first = render_frame(name, 1)
            if first is None:
                check(False, "%s: frame 1 wrote an image" % name)
                continue
            second = render_frame(name, 2)
            check(second is not None, "%s: frame 2 was rendered" % name)
            check(first[0] >= MIN_COVERAGE, "%s: frame 1 has the volume's region (%.2f%%)" % (name, first[0] * 100.0))
            if second is not None:
                check(second[0] >= MIN_COVERAGE, "%s: frame 2 has the volume's region (%.2f%%)" % (name, second[0] * 100.0))
                shift = second[1] - first[1]
                check(shift >= MIN_SHIFT, "%s: the volume moves right between the frames (%.1f%% of the width)" % (name, shift * 100.0))
            yield from show_and_shoot("usd-volume-" + name)

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
