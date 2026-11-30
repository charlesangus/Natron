"""USDVolumeMaterial node: the node's panel, and one material changing
a volume's density and colour in Storm, Cycles and MoonRay renders.

Graph: USDRead of a generated stage (a camera and a dome light), and a USDVolume on the fixture
Tests/fixtures/volume-sphere.0001.vdb, into a USDMerge, then a USDAssignMaterial binding the
USDVolume's prim to a USDVolumeMaterial, USDRenderSettings (camera /World/Cam, 640x360, the
renderer under test) and USDRender, with Viewer1 on the USDRender.

Checks:
  - the panel shows the labels Density, Color, Absorption Color, Anisotropy, Emission Strength,
    Emission Color, Density Grid and Emission Grid; shot usd-volume-material-panel.png;
  - per renderer (one missing from the Default Renderer menu fails, as does one that is listed
    but writes no image), frame 1 is rendered through a Write three times:
      base:  the material's defaults, <renderer>-base-render.png;
      dense: Density 4, <renderer>-dense-render.png;
      red:   Density 4, Color (1, 0.1, 0.1) and Absorption Color black, <renderer>-red-render.png.
    The volume's region of the base render (alpha for a transparent background, else colour
    difference from the border colour, as Cycles' opaque dome-lit frame needs) must cover at
    least 0.5% of the pixels. Over that region the dense render's mean colour must differ from the
    base one, and the red render's red-minus-blue from the dense one's, by at least
    MIN_CHANGE / 255; the red render's mean red must also exceed its mean green and mean blue by
    at least MIN_CHANGE / 255. The viewer is shot on the red look as
    usd-volume-material-<renderer>.png.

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
MIN_CHANGE = 6
BACKGROUND_TOLERANCE = 24
RENDERERS = [
    ("storm", "HdStormRendererPlugin", ("Storm",)),
    ("cycles", "HdCyclesPlugin", ("Cycles",)),
    ("moonray", "HdMoonrayRendererPlugin", ("MoonRay", "Moonray")),
]
PANEL_LABELS = ["Density", "Color", "Absorption Color", "Anisotropy", "Emission Strength", "Emission Color",
                "Density Grid", "Emission Grid"]

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 1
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

    stage_path = os.path.join(OUT, "usd-volume-material-stage.usda")
    with open(stage_path, "w") as f:
        f.write(STAGE)
    vdb = os.path.join(FIXTURES, "volume-sphere.0001.vdb")
    require(os.path.isfile(vdb), "the volume fixture exists")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    volume = make("USDVolume", 200, 0)
    merge = make("USDMerge", 100, 100)
    material = make("USDVolumeMaterial", 300, 100)
    assign = make("USDAssignMaterial", 100, 200)
    settings = make("USDRenderSettings", 100, 300)
    render = make("USDRender", 100, 400)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 500)

    read.getParam("filename").setValue(stage_path)
    volume.getParam("file").setValue(vdb)
    volume_path = volume.getParam("primPath").getValue()
    require(bool(volume_path), "the USDVolume has a prim path")
    assign.getParam("primPattern").setValue(volume_path)
    require(merge.connectInput(0, read), "connect the USDMerge to the USDRead")
    require(merge.connectInput(1, volume), "connect the USDMerge to the USDVolume")
    require(assign.connectInput(0, merge), "connect the USDAssignMaterial's Scene input to the USDMerge")
    require(assign.connectInput(1, material), "connect the USDAssignMaterial's Material input to the USDVolumeMaterial")
    require(settings.connectInput(0, assign), "connect the USDRenderSettings to the USDAssignMaterial")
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
        app.addFormat("usdvolumematerial %dx%d" % size)
        wanted = "%dx%d" % size
        for fmt in (app.getProjectParam("outputFormat"), settings.getParam("NatronParamFormatChoice")):
            if fmt is None:
                continue
            ids = [str(o) for o in fmt.getOptions()]
            index = next((i for i, o in enumerate(ids) if "usdvolumematerial" in o), None)
            if index is None:
                index = next((i for i, o in enumerate(ids) if wanted in o), None)
            if index is not None:
                fmt.setValue(index)
        dims = settings.getParam("NatronParamFormatSize")
        require(dims is not None, "the settings node has a format Size parameter")
        dims.set(size[0], size[1])

    def region_of(path):
        """The (x, y) pixels of the PNG at path that differ from its background, sampled every 2 pixels,
        and the number sampled, or None.

        The background is the median colour of the image border. With a transparent background
        (border alpha below half) a pixel differs when its alpha is above 8; with an opaque one (a
        dome light fills the frame) when a channel differs from the border colour by more than
        BACKGROUND_TOLERANCE.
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

        region = []
        total = 0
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
                    region.append((x, y))
        return region, total

    def mean_over(path, region):
        """The mean (red, green, blue) of the PNG at path over region, in 0-255."""
        image = QImage(path)
        sums = [0.0, 0.0, 0.0]
        for x, y in region:
            c = image.pixelColor(x, y)
            sums[0] += c.red()
            sums[1] += c.green()
            sums[2] += c.blue()
        return [s / len(region) for s in sums]

    writer_state = {}

    def render_frame(name):
        path = os.path.join(OUT, "%s-render.png" % name)
        if os.path.exists(path):
            os.remove(path)
        if "writer" not in writer_state:
            writer_state["writer"] = app.createWriter(path)
            require(writer_state["writer"] is not None, "create a Write")
            writer_state["writer"].setPosition(300, 400)
            require(writer_state["writer"].connectInput(0, render), "connect the Write to the USDRender")
        writer = writer_state["writer"]
        writer.getParam("filename").setValue(path)
        app.renderBlocking(writer, 1, 1)
        if not os.path.isfile(path):
            for node in (render, settings, assign, material, volume, writer):
                message = node.getPersistentMessage() or ""
                if message:
                    report("NOTE %s: %s" % (node.getScriptName(), message))
            return None
        report("SHOT " + path)
        return path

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

    def set_look(density, color, absorption):
        material.getParam("density").setValue(density)
        material.getParam("color").set(color[0], color[1], color[2], 1.0)
        material.getParam("absorptionColor").set(absorption[0], absorption[1], absorption[2], 1.0)

    def main():
        section("panel")
        yield ("sleep", SETTLE_MS)
        opened = yield from open_panel(material)
        check(opened, "the USDVolumeMaterial's settings panel opens")
        yield ("sleep", SETTLE_MS)

        def shown_labels():
            panel = panel_of(material)
            return [str(t).strip().rstrip(":").strip() for t in labels_in(panel)] if panel is not None else []

        yield ("until", lambda: all(w in shown_labels() for w in PANEL_LABELS), POLL_TIMEOUT_S)
        texts = shown_labels()
        report("NOTE panel labels: %r" % (texts,))
        for label in PANEL_LABELS:
            check(label in texts, "the panel shows the label %s" % label)
        shot("usd-volume-material-panel.png")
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

            set_look(1.0, (0.5, 0.5, 0.5), (0.0, 0.0, 0.0))
            yield ("sleep", SETTLE_MS)
            base = render_frame(name + "-base")
            if base is None:
                check(False, "%s: the base look wrote an image" % name)
                continue
            region, total = region_of(base)
            coverage = len(region) / float(total) if total else 0.0
            check(coverage >= MIN_COVERAGE, "%s: the base render has the volume's region (%.2f%%)" % (name, coverage * 100.0))

            set_look(4.0, (0.5, 0.5, 0.5), (0.0, 0.0, 0.0))
            yield ("sleep", SETTLE_MS)
            dense = render_frame(name + "-dense")
            check(dense is not None, "%s: the dense look wrote an image" % name)

            # A black Absorption Color absorbs what Color does not scatter, so Color is the
            # medium's albedo. A white one absorbs nothing: every channel then scatters all its
            # light, red just more densely, and against the bright dome the volume transmits cyan.
            set_look(4.0, (1.0, 0.1, 0.1), (0.0, 0.0, 0.0))
            yield ("sleep", SETTLE_MS)
            red = render_frame(name + "-red")
            check(red is not None, "%s: the red look wrote an image" % name)

            if region and dense is not None:
                before = mean_over(base, region)
                after = mean_over(dense, region)
                change = max(abs(a - b) for a, b in zip(after, before))
                report("NOTE %s: base mean %r, dense mean %r" % (name, before, after))
                check(change >= MIN_CHANGE, "%s: Density 4 changes the volume (%.1f / 255)" % (name, change))
            if region and dense is not None and red is not None:
                plain = mean_over(dense, region)
                tinted = mean_over(red, region)
                change = abs((tinted[0] - tinted[2]) - (plain[0] - plain[2]))
                report("NOTE %s: red mean %r" % (name, tinted))
                check(change >= MIN_CHANGE, "%s: a red Color changes the volume's red against its blue (%.1f / 255)" % (name, change))
                excess = tinted[0] - max(tinted[1], tinted[2])
                check(excess >= MIN_CHANGE, "%s: the red look is red, its red above its green and blue (%.1f / 255)" % (name, excess))
            if red is not None:
                yield from show_and_shoot("usd-volume-material-" + name)

    run(main())
except Exception:
    from guitest import check as _check, finish as _finish
    _check(False, "script error: " + traceback.format_exc())
    _finish()
