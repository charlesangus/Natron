"""A GUI test of the USD Material Builder workflow from end to end. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m352-gui/workflow GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/material_builder_workflow.py <AppImage or build/fast/App/Natron>'

A build-tree Natron does not find the bundled PyPlugs, so material_builder_workflow.natronpath/initGui.py
runs the bundled script, which adds the builder presets, from the source tree.

Sections:
  - preset: the nodes menu's USD/Materials submenu holds the Cycles Principled BSDF builder preset;
    triggering it over the main graph creates one USDMaterialBuilder holding the Output and a
    Principled BSDF wired to the Cycles surface terminal;
  - build: the nodes menu's USDMaterialBuilder item, triggered over the main graph, creates a
    builder holding only its Output;
  - dive in: inside the builder, a Principled BSDF on the Cycles surface terminal reads an image
    texture whose file port an Input feeds, a DwaBaseMaterial sits on the MoonRay surface terminal,
    and both roughnesses are promoted to one builder parameter;
  - comp: a CheckerBoard feeds the builder's image input, and a USDAssignMaterial binds the
    builder's material to a USDCard, viewed in Viewer1;
  - viewer: Storm draws the card with no scene error. Storm has no terminal of the builder's to
    read, so the card shows Storm's fallback material, and its colour is not checked;
  - stage: a probe USDWrite flattens the assign: the card is bound to the material grafted into
    the materials scope, whose Cycles and MoonRay surface outputs connect to the BSDF and the
    DwaBaseMaterial, whose interface input both roughnesses read, and whose texture reads the
    CheckerBoard through a natron:// URI.

Shots, each framed on all it shows: material_builder_workflow_inner.png (the builder's graph), material_builder_workflow_viewer.png
(the scene view alone) and material_builder_workflow_main.png (the main graph).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 700
SCREEN_SIZE = (1920, 1080)
HEADLIGHT = 2
HUD_MARGIN = 40
MIN_CARD_FRACTION = 0.1
COLOUR_DISTANCE = 24
BUILDER = "USDMaterialBuilder"
OUTPUT = "ShaderOutput"
BSDF = "cycles_principled_bsdf"
TEXTURE = "cycles_image_texture"
DWA = "DwaBaseMaterial"
PRESET_OBJECT_NAME = "USDCyclesPrincipledBSDFBuilder"
PRESET_PATH = ["USD", "Materials"]
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
STORM_ID = "HdStormRendererPlugin"
PRIM = "/Wood"
# USDAssignMaterial grafts a Material input's material into the project's materials scope.
MATERIAL = "/materials/Wood"
CARD = "/Card"
PARAM = "surfaceRoughness"
VALUE = 0.35

try:
    import NatronGui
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

    def find_action(menu, matches, path=()):
        """The first action under menu that matches(action) is true for, with the groupings of the
        submenus it sits in; (None, []) when there is none."""
        if menu is None:
            return None, []
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                found, where = find_action(sub, matches, path + (a.property(PROP_GROUPING) or a.text(),))
                if found is not None:
                    return found, where
            elif matches(a):
                return a, list(path)
        return None, []

    def preset_action():
        return find_action(NatronGui.natron.nodesMenu(), lambda a: a.objectName() == PRESET_OBJECT_NAME)

    def builder_action():
        return find_action(NatronGui.natron.nodesMenu(), lambda a: a.property(PROP_ID) == BUILDER)

    def root_names():
        return set(n.getScriptName() for n in app.getChildren())

    def new_nodes(before):
        return [n for n in app.getChildren() if n.getScriptName() not in before]

    def output_of(builder):
        found = [n for n in builder.getChildren() if n.getPluginID() == OUTPUT]
        return found[0] if len(found) == 1 else None

    def terminal_source(output, port):
        ports = list(output.getPorts())
        if port not in ports:
            return None
        source = output.getInput(ports.index(port))
        return source.getScriptName() if source is not None else None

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

    def trigger_over_root(action):
        """Triggers a nodes-menu action as the main graph's user would: the node lands in the graph
        that last had focus, so the main graph gets it first. Returns the root nodes it created."""
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        focused = yield from sg.focus_graph(root)
        check(focused, "the main graph has focus")
        app.clearSelection()
        before = root_names()
        action.trigger()
        yield ("until", lambda: len(new_nodes(before)) > 0, POLL_TIMEOUT_S)
        return new_nodes(before)

    def frame_all(graph):
        """Frames every node of a node graph; the selection must be empty or the graph frames only it."""
        app.clearSelection()
        QMetaObject.invokeMethod(graph, "centerOnAllNodes")
        QApplication.processEvents()

    def rects_overlap(nodes):
        """The script-name pairs of nodes whose position and size rectangles intersect."""
        boxes = [(n.getScriptName(), n.getPosition()[0], n.getPosition()[1], n.getSize()[0], n.getSize()[1])
                 for n in nodes]
        return [(a[0], b[0]) for i, a in enumerate(boxes) for b in boxes[i + 1:]
                if a[1] < b[1] + b[3] and b[1] < a[1] + a[3] and a[2] < b[2] + b[4] and b[2] < a[2] + a[4]]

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

    def viewer_shot(name):
        """Saves the scene view alone, cropped from a screen grab: a widget grab of a GL view can
        come out blank under llvmpipe. Checks that the framed card fills part of the view's
        centre with a colour other than the background's, as a blank view fails to."""
        v = scene_view()
        if v is None:
            check(False, "a scene view exists to save as " + name)
            return
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        image = image.copy(top_left.x(), top_left.y(), v.width(), v.height())
        background = image.pixelColor(2, image.height() - 3)
        x0, x1 = image.width() // 4, image.width() * 3 // 4
        y0, y1 = max(HUD_MARGIN, image.height() // 4), image.height() * 3 // 4
        total = differing = 0
        for y in range(y0, y1, 3):
            for x in range(x0, x1, 3):
                c = image.pixelColor(x, y)
                total += 1
                if (abs(c.red() - background.red()) > COLOUR_DISTANCE or abs(c.green() - background.green()) > COLOUR_DISTANCE
                        or abs(c.blue() - background.blue()) > COLOUR_DISTANCE):
                    differing += 1
        fraction = differing / float(max(total, 1))
        check(fraction >= MIN_CARD_FRACTION, "the card differs from the background over %.0f%% of the view's centre (need %.0f%%)"
              % (fraction * 100, MIN_CARD_FRACTION * 100))
        path = os.path.join(gt.OUT, name)
        if image.save(path):
            report("SHOT " + path)

    def read_stage(source):
        """Flattens source through a probe writer to a fresh .usda, natron:// URIs kept, and opens it."""
        path = os.path.join(work_dir, "workflow.usda")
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

    def surface_shader(material, renderer):
        output = material.GetSurfaceOutput(renderer)
        source = output.GetConnectedSource() if output else None
        return source[0].GetPrim() if source else None

    def check_stage(stage, bsdf, texture, dwa, checker):
        material = UsdShade.Material(stage.GetPrimAtPath(MATERIAL))
        require(bool(material), "the stage has the builder's material at %s" % MATERIAL)
        card = stage.GetPrimAtPath(CARD)
        require(card.IsValid(), "the stage has the card at %s" % CARD)
        bound = UsdShade.MaterialBindingAPI(card).ComputeBoundMaterial()[0]
        check(bool(bound) and bound.GetPath() == material.GetPath(),
              "the card is bound to %s (got %r)" % (MATERIAL, str(bound.GetPath()) if bound else None))

        for renderer, node in (("cycles", bsdf), ("moonray", dwa)):
            check(material.GetPrim().GetAttribute("outputs:%s:surface" % renderer).IsValid(),
                  "the material has outputs:%s:surface" % renderer)
            prim = surface_shader(material, renderer)
            expected = material.GetPath().AppendChild(renderer).AppendChild(node.getScriptName())
            check(prim is not None and prim.GetPath() == expected,
                  "outputs:%s:surface connects to %s (got %r)" % (renderer, expected, str(prim.GetPath()) if prim else None))

        interface = material.GetInput(PARAM)
        if check(interface.GetAttr().IsValid(), "the material has the interface input %s" % PARAM):
            value = interface.Get()
            check(value is not None and abs(value - VALUE) < 1e-6,
                  "the interface input holds %r (got %r)" % (VALUE, value))
        for renderer, node in (("cycles", bsdf), ("moonray", dwa)):
            path = material.GetPath().AppendChild(renderer).AppendChild(node.getScriptName())
            shader = UsdShade.Shader(stage.GetPrimAtPath(path))
            source = shader.GetInput("roughness").GetConnectedSource() if shader else None
            check(bool(source) and source[0].GetPrim() == material.GetPrim() and source[1] == PARAM,
                  "%s.roughness reads the material's %s" % (node.getScriptName(), PARAM))

        texture_path = material.GetPath().AppendChild("cycles").AppendChild(texture.getScriptName())
        bsdf_shader = UsdShade.Shader(stage.GetPrimAtPath(material.GetPath().AppendChild("cycles").AppendChild(bsdf.getScriptName())))
        source = bsdf_shader.GetInput("base_color").GetConnectedSource() if bsdf_shader else None
        check(bool(source) and source[0].GetPath() == texture_path and source[1] == "color",
              "the BSDF's base_color reads the texture's color")
        texture_shader = UsdShade.Shader(stage.GetPrimAtPath(texture_path))
        filename = texture_shader.GetInput("filename") if texture_shader else None
        value = filename.Get() if filename else None
        uri = value.path if isinstance(value, Sdf.AssetPath) else None
        prefix = "natron://%s/" % checker.getScriptName()
        check(uri is not None and uri.startswith(prefix),
              "the texture's filename is a natron:// URI of %s (got %r)" % (checker.getScriptName(), uri))

    def main():
        gt.section("startup")
        ok = yield ("until", lambda: sg.root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main graph is up")
        size = QGuiApplication.primaryScreen().size()
        check((size.width(), size.height()) == SCREEN_SIZE, "the screen is %dx%d (got %dx%d)"
              % (SCREEN_SIZE + (size.width(), size.height())))

        gt.section("preset")
        ok = yield ("until", lambda: preset_action()[0] is not None, POLL_TIMEOUT_S)
        require(ok, "the nodes menu holds %s" % PRESET_OBJECT_NAME)
        action, where = preset_action()
        check(where == PRESET_PATH, "the preset sits under %s (got %r)" % ("/".join(PRESET_PATH), where))
        created = yield from trigger_over_root(action)
        require(len(created) == 1, "the preset creates one node in the main graph (got %d)" % len(created))
        preset = created[0]
        check(preset.getPluginID() == BUILDER, "the preset creates a %s (got %s)" % (BUILDER, preset.getPluginID()))
        children = sorted(n.getPluginID() for n in preset.getChildren())
        check(children == sorted([BSDF, OUTPUT]), "the preset holds the Output and a Principled BSDF (got %r)" % children)
        preset_output = output_of(preset)
        bsdfs = [n for n in preset.getChildren() if n.getPluginID() == BSDF]
        if check(preset_output is not None and len(bsdfs) == 1, "the preset's Output and BSDF are found"):
            check(terminal_source(preset_output, "cycles_surface") == bsdfs[0].getScriptName(),
                  "the preset's BSDF feeds the Cycles surface terminal")
        preset_output = None
        bsdfs = None
        preset.destroy()
        preset = None
        yield ("sleep", SETTLE_MS)

        gt.section("build")
        action, where = builder_action()
        require(action is not None, "the nodes menu holds %s" % BUILDER)
        created = yield from trigger_over_root(action)
        require(len(created) == 1, "the nodes menu item creates one node in the main graph (got %d)" % len(created))
        builder = created[0]
        require(builder.getPluginID() == BUILDER, "the item creates a %s (got %s)" % (BUILDER, builder.getPluginID()))
        builder.setPosition(0, 150)
        builder.getParam("primPath").setValue(PRIM)
        children = [n.getPluginID() for n in builder.getChildren()]
        check(children == [OUTPUT], "a new builder holds only its Output (got %r)" % children)
        output = output_of(builder)
        require(output is not None, "the builder's Output is found")

        gt.section("dive in")
        require(sg.open_graph(app, builder), "dive into the builder")
        inner_view = sg.graph_of(builder)
        require(inner_view is not None and inner_view.isVisible(), "the builder's graph is shown")
        x, y = output.getPosition()[0:2]
        bsdf = sg.create(app, BSDF, x - 300, y, builder)
        texture = sg.create(app, TEXTURE, x - 600, y, builder)
        inner_input = sg.create(app, "Input", x - 900, y, builder)
        row1 = [output, bsdf, texture, inner_input]
        # Node sizes are zero until the graph view lays the nodes out.
        sized = yield ("until", lambda: all(n.getSize()[1] > 0 for n in row1), POLL_TIMEOUT_S)
        require(sized, "the first row's nodes are laid out")
        row2_y = y + max(n.getSize()[1] for n in row1) + 80
        dwa = sg.create(app, DWA, x - 300, row2_y, builder)
        sg.connect(texture, "color", bsdf, "base_color")
        connect_input_node(inner_input, texture, "filename")
        connect_terminal(bsdf, output, "cycles_surface")
        connect_terminal(dwa, output, "moonray_surface")
        check(terminal_source(output, "cycles_surface") == bsdf.getScriptName(), "the BSDF feeds the Cycles surface terminal")
        check(terminal_source(output, "moonray_surface") == dwa.getScriptName(), "the DwaBaseMaterial feeds the MoonRay surface terminal")
        check(sg.input_source(texture, "filename") == inner_input.getScriptName(), "the Input feeds the texture's filename")

        promoted = builder.createDoubleParam(PARAM, "Surface Roughness")
        require(promoted is not None, "create the builder's %s parameter" % PARAM)
        promoted.setValue(bsdf.getParam("roughness").getValue())
        builder.refreshUserParamsGUI()
        check(promoted.setAsAlias(bsdf.getParam("roughness")), "promote the BSDF's roughness")
        check(promoted.setAsAlias(dwa.getParam("roughness")), "connect the DwaBaseMaterial's roughness to the same parameter")
        promoted.setValue(VALUE)

        inner_view = sg.graph_of(builder)
        inner_nodes = [inner_input, texture, bsdf, output, dwa]
        overlaps = rects_overlap(inner_nodes)
        check(not overlaps, "the builder's nodes do not overlap (%r)" % (overlaps,))
        frame_all(inner_view)
        inner_view = None
        yield ("sleep", SETTLE_MS)
        gt.shot("material_builder_workflow_inner.png")

        gt.section("comp")
        require(builder.getMaxInputCount() == 1, "the inner Input gives the builder one input (got %d)" % builder.getMaxInputCount())
        report("NOTE the builder's input is labelled %r" % builder.getInputLabel(0))
        checker = sg.create(app, "CheckerBoard", 0, 0)
        require(builder.connectInput(0, checker), "connect the CheckerBoard to the builder's image input")
        card = sg.create(app, "USDCard", 300, 0)
        card.getParam("primPath").setValue(CARD)
        assign = sg.create(app, "USDAssignMaterial", 300, 150)
        assign.getParam("primPattern").setValue(CARD)
        require(assign.connectInput(0, card), "connect the card to the assign's Scene input")
        require(assign.connectInput(1, builder), "connect the builder to the assign's Material input")
        # Scene Lights, the default, draws Storm's surfaces black on a stage with no light.
        lighting = NatronEngine.natron.getSettings().getParam("viewer3DLighting")
        require(lighting is not None, "Preferences have a viewer3DLighting parameter")
        original_lighting = lighting.getValue()
        lighting.setValue(HEADLIGHT)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(300, 300)
        require(viewer.connectInput(0, assign), "connect Viewer1 to the assign")

        gt.section("viewer")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = scene_view()
        check(ok, "the scene view draws the card with no error (error %r)"
              % (v.property("natronSceneError") if v is not None else None,))
        renderer = v.property("natronSceneRenderer") if v is not None else None
        check(renderer == STORM_ID, "the scene view renders with Storm (got %r)" % renderer)
        check(v is not None and v.property("natronSceneLighting") == "headlight", "the scene view uses the headlight")
        v = None
        frame_scene()
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the framed scene view is drawn")
        yield ("sleep", SETTLE_MS)
        viewer_shot("material_builder_workflow_viewer.png")
        lighting.setValue(original_lighting)

        gt.section("stage")
        stage = read_stage(assign)
        require(stage is not None, "the probe writer flattens the assigned card")
        check_stage(stage, bsdf, texture, dwa, checker)
        stage = None

        gt.section("main graph")
        gt.close_all_panels()
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown again")
        app.clearSelection()
        frame_all(root)
        root = None
        yield ("sleep", SETTLE_MS)
        gt.shot("material_builder_workflow_main.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(main())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
