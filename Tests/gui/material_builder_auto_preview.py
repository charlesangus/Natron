"""Storm draws a USD Material Builder's automatic preview: the translated colour and plate of a
Cycles look and of a MoonRay look, neither with a Preview Surface wired. Driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m356-gui/auto_preview GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/material_builder_auto_preview.py <AppImage or build/fast/App/Natron>'

Graph: an orange and teal CheckerBoard plate feeds two builders. /CyclesLook holds a Principled
BSDF whose Base Color reads an Image Texture of the plate, on cycles_surface. /MoonRayLook holds a
DwaBaseMaterial whose albedo reads an ImageMap of the plate, on moonray_surface. Each is assigned
to a card, the cards side by side through a USDMerge into Viewer1, drawn by Storm with the
headlight.

Checks: a probe USDWrite flattens the scene, and each material's universal surface is a
UsdPreviewSurface whose diffuseColor reads a UsdUVTexture of the plate's natron:// URI. Each card
shows the plate's colours rather than flat grey. Then a mapped knob of each surface is edited (the
BSDF's emission to blue, the DwaBaseMaterial's emission to green), and the preview's emissiveColor
and the drawn cards follow.

Screenshots: material_builder_auto_preview_before.png and material_builder_auto_preview_after.png
(the scene view alone), and material_builder_auto_preview_inner.png (the Cycles builder's graph).
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status
0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
HEADLIGHT = 2
STORM_ID = "HdStormRendererPlugin"
BUILDER = "USDMaterialBuilder"
OUTPUT = "ShaderOutput"
ORANGE = (0.9, 0.35, 0.05, 1.0)
TEAL = (0.05, 0.55, 0.6, 1.0)
# The default card is the project format's aspect wide and one unit high.
CARD_OFFSET = 1.1
# A pixel is coloured when its channels spread by more than this, as grey's do not.
SATURATION = 40
MIN_COLOURED_FRACTION = 0.2
MIN_CHANNEL_GAIN = 20

LOOKS = {
    "cycles": {
        "prim": "/CyclesLook",
        "card": "/CyclesCard",
        "surface": "cycles_principled_bsdf",
        "texture": "cycles_image_texture",
        "file_port": "filename",
        "texture_output": "color",
        "color_port": "base_color",
        "terminal": "cycles_surface",
        "edits": (("emission_color", (0.0, 0.0, 1.0)), ("emission_strength", 1.0)),
        "emissive": (0.0, 0.0, 1.0),
        "channel": 2,
        "x": -CARD_OFFSET,
    },
    "moonray": {
        "prim": "/MoonRayLook",
        "card": "/MoonRayCard",
        "surface": "DwaBaseMaterial",
        "texture": "ImageMap",
        "file_port": "texture",
        "texture_output": "out",
        "color_port": "albedo",
        "terminal": "moonray_surface",
        "edits": (("emission", (0.0, 1.0, 0.0)), ("show_emission", True)),
        "emissive": (0.0, 1.0, 0.0),
        "channel": 1,
        "x": CARD_OFFSET,
    },
}

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication
    from pxr import Sdf, Usd, UsdShade

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    work_dir = os.path.join(gt.OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def material_path(look):
        """USDAssignMaterial grafts a Material input's material into the project's materials scope."""
        return "/materials" + look["prim"]

    def output_of(builder):
        found = [n for n in builder.getChildren() if n.getPluginID() == OUTPUT]
        return found[0] if len(found) == 1 else None

    def connect_terminal(shader, output, port):
        ports = list(output.getPorts())
        require(port in ports, "the Output has a %s terminal" % port)
        require(output.connectInput(ports.index(port), shader), "connect %s to %s" % (shader.getScriptName(), port))

    def connect_input_node(inner_input, dest, port):
        if port not in list(dest.getPorts()):
            require(dest.showPort(port), "show %s.%s" % (dest.getScriptName(), port))
        index = sg.input_index(dest, port)
        require(index >= 0, "%s has an input for %s" % (dest.getScriptName(), port))
        require(dest.connectInput(index, inner_input), "connect %s to %s.%s"
                % (inner_input.getScriptName(), dest.getScriptName(), port))

    def set_value(node, name, value):
        param = node.getParam(name)
        require(param is not None, "%s has a %s knob" % (node.getScriptName(), name))
        if isinstance(value, tuple):
            param.set(*value)
        else:
            param.setValue(value)

    def build_look(name, look, plate, x):
        """A builder whose only network is the look's surface reading the plate through its texture."""
        builder = sg.create(app, BUILDER, x, 150)
        builder.getParam("primPath").setValue(look["prim"])
        output = output_of(builder)
        require(output is not None, "the %s builder's Output is found" % name)
        ox, oy = output.getPosition()[0:2]
        surface = sg.create(app, look["surface"], ox - 300, oy, builder)
        texture = sg.create(app, look["texture"], ox - 600, oy, builder)
        inner_input = sg.create(app, "Input", ox - 900, oy, builder)
        sg.connect(texture, look["texture_output"], surface, look["color_port"])
        connect_input_node(inner_input, texture, look["file_port"])
        connect_terminal(surface, output, look["terminal"])
        ports = list(output.getPorts())
        require("preview_surface" in ports, "the Output has a preview_surface terminal")
        check(output.getInput(ports.index("preview_surface")) is None, "the %s builder's Preview Surface is empty" % name)
        require(builder.getMaxInputCount() == 1, "the %s builder has one image input" % name)
        require(builder.connectInput(0, plate), "connect the plate to the %s builder" % name)
        return builder, surface

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def frame_scene():
        """Presses the scene view's Frame All key (A)."""
        v = scene_view()
        if v is None:
            return
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()

    def grab_view(name):
        """The scene view alone, cropped from a screen grab (a widget grab of a GL view can come out
        blank under llvmpipe), saved under name; None when there is no view."""
        v = scene_view()
        if v is None:
            check(False, "a scene view exists to save as " + name)
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        image = image.copy(top_left.x(), top_left.y(), v.width(), v.height())
        path = os.path.join(gt.OUT, name)
        if image.save(path):
            report("SHOT " + path)
        return image

    def card_stats(image, look):
        """(fraction of coloured pixels, mean (r, g, b)) over the middle of the look's half of the view."""
        w, h = image.width(), image.height()
        x0, x1 = (w * 15 // 100, w * 40 // 100) if look["x"] < 0 else (w * 60 // 100, w * 85 // 100)
        y0, y1 = h * 40 // 100, h * 60 // 100
        total = coloured = 0
        sums = [0, 0, 0]
        for y in range(y0, y1, 3):
            for x in range(x0, x1, 3):
                c = image.pixelColor(x, y)
                rgb = (c.red(), c.green(), c.blue())
                total += 1
                if max(rgb) - min(rgb) > SATURATION:
                    coloured += 1
                for i in range(3):
                    sums[i] += rgb[i]
        total = max(total, 1)
        return coloured / float(total), [s / float(total) for s in sums]

    def read_stage(source):
        """Flattens source through a probe writer to a fresh .usda, natron:// URIs kept, and opens it."""
        read_stage.count += 1
        path = os.path.join(work_dir, "auto_preview%d.usda" % read_stage.count)
        probe = sg.create(app, "USDWrite", 600, 450)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        probe.getParam("exportLiveTextures").setValue(False)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        probe.destroy()
        return Usd.Stage.Open(path) if os.path.isfile(path) else None
    read_stage.count = 0

    def preview_surface(stage, look):
        material = UsdShade.Material(stage.GetPrimAtPath(material_path(look)))
        if not material:
            return None
        output = material.GetSurfaceOutput()
        source = output.GetConnectedSource() if output else None
        return UsdShade.Shader(source[0].GetPrim()) if source else None

    def check_preview(stage, name, look, plate):
        surface = preview_surface(stage, look)
        require(surface is not None, "the %s material's outputs:surface reads a shader" % name)
        check(surface.GetShaderId() == "UsdPreviewSurface", "the %s preview is a UsdPreviewSurface (got %r)"
              % (name, surface.GetShaderId()))
        expected = material_path(look) + "/preview"
        check(str(surface.GetPath().GetParentPath()) == expected,
              "the %s preview is under %s (got %s)" % (name, expected, surface.GetPath()))
        source = surface.GetInput("diffuseColor").GetConnectedSource() if surface.GetInput("diffuseColor") else None
        texture = UsdShade.Shader(source[0].GetPrim()) if source else None
        if not check(texture is not None and texture.GetShaderId() == "UsdUVTexture",
                     "the %s preview's diffuseColor reads a UsdUVTexture" % name):
            return
        value = texture.GetInput("file").Get() if texture.GetInput("file") else None
        uri = value.path if isinstance(value, Sdf.AssetPath) else None
        prefix = "natron://%s/" % plate.getScriptName()
        check(uri is not None and uri.startswith(prefix),
              "the %s preview's texture reads the plate's natron:// URI (got %r)" % (name, uri))

    def emissive(stage, look):
        surface = preview_surface(stage, look)
        value = surface.GetInput("emissiveColor").Get() if surface and surface.GetInput("emissiveColor") else None
        return tuple(round(float(v), 4) for v in value) if value is not None else None

    def main():
        gt.section("graph")
        plate = sg.create(app, "CheckerBoard", 0, 0)
        for param, colour in (("color0", ORANGE), ("color1", TEAL), ("color2", ORANGE), ("color3", TEAL)):
            set_value(plate, param, colour)
        builders = {}
        surfaces = {}
        merge = sg.create(app, "USDMerge", 150, 450)
        for index, name in enumerate(("cycles", "moonray")):
            look = LOOKS[name]
            x = index * 300
            builders[name], surfaces[name] = build_look(name, look, plate, x)
            card = sg.create(app, "USDCard", x + 150, 150)
            card.getParam("primPath").setValue(look["card"])
            card.getParam("translate").set(look["x"], 0.0, 0.0)
            assign = sg.create(app, "USDAssignMaterial", x + 150, 300)
            assign.getParam("primPattern").setValue(look["card"])
            require(assign.connectInput(0, card), "connect the %s card to its assign" % name)
            require(assign.connectInput(1, builders[name]), "connect the %s builder to its assign" % name)
            require(merge.connectInput(index, assign), "connect the %s assign to the merge" % name)

        stage = read_stage(merge)
        require(stage is not None, "the probe writer flattens the scene")
        for name in ("cycles", "moonray"):
            check_preview(stage, name, LOOKS[name], plate)
        stage = None

        # Scene Lights, the default, draws Storm's surfaces black on a stage with no light.
        lighting = NatronEngine.natron.getSettings().getParam("viewer3DLighting")
        require(lighting is not None, "Preferences have a viewer3DLighting parameter")
        original_lighting = lighting.getValue()
        lighting.setValue(HEADLIGHT)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(150, 600)
        require(viewer.connectInput(0, merge), "connect Viewer1 to the merge")

        gt.section("before")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = scene_view()
        check(ok, "the scene view draws the cards with no error (error %r)"
              % (v.property("natronSceneError") if v is not None else None,))
        renderer = v.property("natronSceneRenderer") if v is not None else None
        check(renderer == STORM_ID, "the scene view renders with Storm (got %r)" % renderer)
        v = None
        frame_scene()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the framed scene view is drawn")
        yield ("sleep", SETTLE_MS)
        before = grab_view("material_builder_auto_preview_before.png")
        require(before is not None, "the scene view is grabbed before the edit")
        means = {}
        for name in ("cycles", "moonray"):
            fraction, means[name] = card_stats(before, LOOKS[name])
            check(fraction >= MIN_COLOURED_FRACTION,
                  "the %s card shows the plate's colours, not grey, over %.0f%% of its middle (need %.0f%%)"
                  % (name, fraction * 100, MIN_COLOURED_FRACTION * 100))

        gt.section("edit")
        for name in ("cycles", "moonray"):
            for param, value in LOOKS[name]["edits"]:
                set_value(surfaces[name], param, value)
        stage = read_stage(merge)
        require(stage is not None, "the probe writer flattens the edited scene")
        for name in ("cycles", "moonray"):
            got = emissive(stage, LOOKS[name])
            check(got == LOOKS[name]["emissive"], "the %s preview's emissiveColor follows the edit (got %r)" % (name, got))
        stage = None
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the edited scene view is drawn")
        yield ("sleep", SETTLE_MS)
        after = grab_view("material_builder_auto_preview_after.png")
        require(after is not None, "the scene view is grabbed after the edit")
        for name in ("cycles", "moonray"):
            channel = LOOKS[name]["channel"]
            gain = card_stats(after, LOOKS[name])[1][channel] - means[name][channel]
            check(gain >= MIN_CHANNEL_GAIN, "the %s card's %s rises by %.0f after the edit (need %d)"
                  % (name, "rgb"[channel], gain, MIN_CHANNEL_GAIN))
        lighting.setValue(original_lighting)

        gt.section("inner graph")
        gt.close_all_panels()
        require(sg.open_graph(app, builders["cycles"]), "dive into the Cycles builder")
        inner = sg.graph_of(builders["cycles"])
        if inner is not None:
            app.clearSelection()
            QMetaObject.invokeMethod(inner, "centerOnAllNodes")
            QApplication.processEvents()
        inner = None
        yield ("sleep", SETTLE_MS)
        gt.shot("material_builder_auto_preview_inner.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(main())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
