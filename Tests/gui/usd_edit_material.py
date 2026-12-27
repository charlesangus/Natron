"""A GUI test of the USDEditMaterial workflow end to end. It is driven by Tests/gui/run-gui-test.sh
(1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1080-gui/edit GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/usd_edit_material.py <AppImage or build/fast/App/Natron>'

Graph: USDRead(a scene layering Tests/fixtures/material-edit/blender-shape.usda under a sphere bound
to /Looks/Body) -> USDEditMaterial -> Viewer1. The
fixture holds /Looks/Body, a MaterialX material whose surface reads a NodeGraphs group of shaders.

In order: Load builds the network of /Looks/Body, and the stage out of the node is the scene as it
came in. Inside the node the NodeGraphs Group is entered, the Mix's `mix` value is edited and the
Mix's `fg` input is rewired from the Diffuse to the Glossy; the stage then holds both edits. Saving
and reloading the project keeps them, and Load again keeps them too. Reset To Scene drops them: the
network and the stage are the fixture's again.

Shots: usd_edit_material_panel.png (the node's panel), usd_edit_material_network.png (the node's
network), usd_edit_material_inside.png (inside the Group, edited) and usd_edit_material_viewer.png
(the viewer).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 600
STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SCREEN_SIZE = (1920, 1080)
EDIT = "USDEditMaterial"
GROUP = "ShaderGroup"
FIXTURE = "material-edit/blender-shape.usda"
MATERIAL = "/Looks/Body"
GRAPH = MATERIAL + "/NodeGraphs"
MIX_PATH = GRAPH + "/Mix"
LOADED_MIX = 0.3
EDITED_MIX = 0.6
LOADED_SOURCE = "Diffuse"
EDITED_SOURCE = "Glossy"

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    import guitest as gt
    from guitest import check, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def find(root, name):
        """The node below root whose script name or label is name, at any depth."""
        for child in root.getChildren():
            if name in (child.getScriptName(), child.getLabel()):
                return child
            if child.getPluginID() == GROUP:
                found = find(child, name)
                if found is not None:
                    return found
        return None

    def dive(graph, name):
        title = pg.items(graph, "title", name)
        require(bool(title), "%s draws a title" % name)
        local = QPointF(pg.view_point(graph, title[0]))
        event = QMouseEvent(QEvent.MouseButtonDblClick, local, graph.viewport().mapToGlobal(local), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()

    def write_scene():
        """A scene that layers the fixture under a sphere bound to its material, so the viewer has
        geometry to shade. The fixture itself has none."""
        path = os.path.join(os.path.abspath(gt.OUT), "usd_edit_material_scene.usda")
        fixture = os.path.join(gt.FIXTURES, FIXTURE)
        with open(path, "w") as f:
            f.write("""#usda 1.0
(
    defaultPrim = "World"
    subLayers = [@%s@]
    upAxis = "Y"
)

def Xform "World" (
    kind = "component"
)
{
    def Sphere "Ball" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        double radius = 1
        rel material:binding = <%s>
    }
}
""" % (fixture, MATERIAL))
        return path

    def material_stage(host, edit_name, number):
        """Flattens the node's output scene to a .usda through a probe USDWrite and opens it with pxr."""
        from pxr import Usd
        probe = sg.create(host, "USDWrite", 4000, 4400 + 200 * number)
        probe.getParam("exportMode").setValue(2)
        path = os.path.join(os.path.abspath(gt.OUT), "usd_edit_material_probe%d.usda" % number)
        if os.path.exists(path):
            os.remove(path)
        probe.getParam("filename").setValue(path)
        require(probe.connectInput(0, host.getNode(edit_name)), "connect the probe writer to the node")
        host.renderBlocking(probe, 1, 1)
        require(os.path.isfile(path), "the probe writer wrote " + path)
        return Usd.Stage.Open(path)

    def stage_mix(stage):
        from pxr import UsdShade
        prim = stage.GetPrimAtPath(MIX_PATH)
        require(bool(prim), "the stage holds " + MIX_PATH)
        return UsdShade.Shader(prim)

    def stage_values(stage):
        """(the Mix's mix value, the name of the prim its fg input reads)."""
        mix = stage_mix(stage)
        value = mix.GetInput("mix").Get()
        sources = mix.GetInput("fg").GetAttr().GetConnections()
        return value, (sources[0].GetPrimPath().name if sources else None)

    def check_stage(stage, mix, source, when):
        value, fg = stage_values(stage)
        check(value is not None and abs(value - mix) < 1e-4, "%s, the stage's mix is %s (%r)" % (when, mix, value))
        check(fg == source, "%s, the stage's fg reads %s (%r)" % (when, source, fg))
        body = stage.GetPrimAtPath(MATERIAL)
        check(bool(body) and body.GetTypeName() == "Material", "%s, %s is still a material" % (when, MATERIAL))
        check(bool(stage.GetPrimAtPath(GRAPH + "/Image")), "%s, the shaders that were not edited are on the stage" % when)

    def network_values(edit):
        mix = find(edit, "Mix")
        require(mix is not None, "the network has a Mix")
        value = mix.getParam("mix")
        require(value is not None, "the Mix has a mix value")
        return mix, value.getValue(), sg.input_source(mix, "fg")

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def open_panel(node):
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)
        app.clearSelection()
        app.selectNode(node, True)
        QApplication.processEvents()
        view = sg.show_root_graph(app)
        require(view is not None, "a node graph is shown")
        QMetaObject.invokeMethod(hold(view), "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "the node's settings panel opens")

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        size = QGuiApplication.primaryScreen().size()
        check((size.width(), size.height()) == SCREEN_SIZE, "the screen is %dx%d (got %dx%d)"
              % (SCREEN_SIZE + (size.width(), size.height())))

        gt.section("load")
        read = sg.create(app, "USDRead", -400, 0)
        read.getParam("filename").setValue(write_scene())
        edit = sg.create(app, EDIT, 0, 0)
        edit_name = edit.getScriptName()
        require(edit.connectInput(0, read), "connect the node to the USDRead")
        viewer = app.getNode("Viewer1")
        viewer.setPosition(0, 200)
        require(viewer.connectInput(0, edit), "connect the Viewer to the node")
        edit.getParam("materialPath").setValue(MATERIAL)
        yield ("sleep", SETTLE_MS)
        loaded = edit.loadMaterial(False)
        check(loaded, "Load builds the network (%s)" % edit.getMaterialLoadReport())
        yield ("sleep", SETTLE_MS)
        group = find(edit, "NodeGraphs")
        require(group is not None and group.getPluginID() == GROUP, "the network holds the NodeGraphs Group")
        mix, value, source = network_values(edit)
        check(abs(value - LOADED_MIX) < 1e-4 and source == LOADED_SOURCE,
              "the network holds the loaded mix and fg (%r, %r)" % (value, source))
        stage = material_stage(app, edit_name, 1)
        check_stage(stage, LOADED_MIX, LOADED_SOURCE, "loaded")
        yield from open_panel(edit)
        gt.shot("usd_edit_material_panel.png")

        gt.section("dive")
        graph = yield from pg.show_builder(app, edit)
        require(graph is not None, "the node's graph is shown")
        graph.centerOn(QPointF(300, 150))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_network.png")
        dive(graph, pg.full_name(edit, group))
        ok = yield ("until", lambda: sg.graph_of(group) is not None, POLL_TIMEOUT_S)
        require(ok, "Shift and double-click on the Group opens its graph")
        inside = sg.graph_of(group)
        require(sg.show_view(app, inside), "the Group's graph is shown")

        gt.section("edit")
        mix, _, _ = network_values(edit)
        mix.getParam("mix").setValue(EDITED_MIX)
        yield ("sleep", SETTLE_MS)
        stage = material_stage(app, edit_name, 2)
        value, fg = stage_values(stage)
        check(abs(value - EDITED_MIX) < 1e-4, "the edited value reaches the stage (%r)" % value)
        check(fg == LOADED_SOURCE, "the link is still the loaded one (%r)" % fg)

        gt.section("rewire")
        glossy = find(edit, EDITED_SOURCE)
        require(glossy is not None, "the Group holds the Glossy")
        # connectInput() refuses an input that is already connected.
        mix.disconnectInput(sg.input_index(mix, "fg"))
        sg.connect(glossy, "out", mix, "fg")
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(mix, "fg") == EDITED_SOURCE, "the Mix's fg reads the Glossy")
        stage = material_stage(app, edit_name, 3)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "edited")
        inside.centerOn(QPointF(300, 150))
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_inside.png")

        gt.section("save and reload")
        path = os.path.join(os.path.abspath(gt.OUT), "usd_edit_material.ntpz")
        host, edit = yield from pg.save_and_reload(app, path, edit_name)
        mix, value, source = network_values(edit)
        check(abs(value - EDITED_MIX) < 1e-4 and source == EDITED_SOURCE,
              "the reloaded network keeps the edits (%r, %r)" % (value, source))
        check(str(edit.getParam("materialPath").getValue()) == MATERIAL, "the reloaded node keeps Material Path")
        stage = material_stage(host, edit_name, 4)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "reloaded")

        gt.section("load again")
        loaded = edit.loadMaterial(False)
        check(loaded, "Load again goes through (%s)" % edit.getMaterialLoadReport())
        yield ("sleep", SETTLE_MS)
        mix, value, source = network_values(edit)
        check(abs(value - EDITED_MIX) < 1e-4 and source == EDITED_SOURCE,
              "the edits survive Load (%r, %r)" % (value, source))
        stage = material_stage(host, edit_name, 5)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "reloaded and loaded")

        gt.section("reset")
        reset = edit.resetMaterialToScene()
        check(reset, "Reset To Scene goes through (%s)" % edit.getMaterialLoadReport())
        yield ("sleep", SETTLE_MS)
        mix, value, source = network_values(edit)
        check(abs(value - LOADED_MIX) < 1e-4 and source == LOADED_SOURCE,
              "the edits are gone from the network (%r, %r)" % (value, source))
        stage = material_stage(host, edit_name, 6)
        check_stage(stage, LOADED_MIX, LOADED_SOURCE, "reset")
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_viewer.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
