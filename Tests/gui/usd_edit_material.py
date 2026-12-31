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
network and the stage are the fixture's again. The node's graph and the loaded Group's each hold a
Viewer, and Reset To Scene keeps the node's.

After the load every wire in the node's graph and in the Group runs left to right, and each node is
named after its shader type (the Mix is mtlx_mix).

Shots: usd_edit_material_panel.png (the node's panel), usd_edit_material_network.png (the node's
network as loaded), usd_edit_material_inside_loaded.png (inside the Group as loaded),
usd_edit_material_inside.png (inside the Group, edited) and usd_edit_material_viewer.png (the viewer).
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
VIEWER = "Viewer"
FIXTURE = "material-edit/blender-shape.usda"
MATERIAL = "/Looks/Body"
GRAPH = MATERIAL + "/NodeGraphs"
MIX_PATH = GRAPH + "/Mix"
LOADED_MIX = 0.3
EDITED_MIX = 0.6
# Prim names on the stage; the load names each node after its shader type.
LOADED_SOURCE = "Diffuse"
EDITED_SOURCE = "Glossy"
MIX_NODE = "mtlx_mix"
LOADED_SOURCE_NODE = "mtlx_oren_nayar_diffuse_bsdf"
EDITED_SOURCE_NODE = "mtlx_dielectric_bsdf_Glossy"

try:
    import math

    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTabWidget

    import graph_frame_util as gf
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

    def viewers_in(root):
        """The script names of the Viewers directly inside root."""
        return [child.getScriptName() for child in root.getChildren() if child.getPluginID() == VIEWER]

    def check_flow(root, where):
        """Checks that every wire between two nodes directly inside root, Viewers left out, leaves
        its source's right edge left of its target's left edge."""
        children = [c for c in root.getChildren() if c.getPluginID() != VIEWER]
        names = set(c.getScriptName() for c in children)
        backward = []
        wires = 0
        for target in children:
            tx = target.getPosition()[0]
            for i in range(target.getMaxInputCount()):
                source = target.getInput(i)
                if source is None or source.getScriptName() not in names:
                    continue
                wires += 1
                sx = source.getPosition()[0]
                sw = source.getSize()[0]
                if sx + sw > tx:
                    backward.append("%s -> %s (%g + %g > %g)" % (source.getScriptName(), target.getScriptName(), sx, sw, tx))
        check(wires > 0, "%s holds wires" % where)
        check(not backward, "every wire in %s runs left to right (%r)" % (where, backward))

    def dive(graph, name):
        title = pg.items(graph, "title", name)
        require(bool(title), "%s draws a title" % name)
        local = QPointF(pg.view_point(graph, title[0]))
        event = QMouseEvent(QEvent.MouseButtonDblClick, local, graph.viewport().mapToGlobal(local), Qt.LeftButton, Qt.LeftButton, Qt.ShiftModifier)
        QApplication.sendEvent(graph.viewport(), event)
        QApplication.processEvents()

    def sphere_mesh(rings=24, segments=48):
        """(points, face vertex counts, face vertex indices, per-vertex st) of a unit UV sphere."""
        points = [(0.0, 1.0, 0.0)]
        st = [(0.5, 1.0)]
        for r in range(1, rings):
            phi = math.pi * r / rings
            for s in range(segments):
                theta = 2.0 * math.pi * s / segments
                points.append((math.sin(phi) * math.cos(theta), math.cos(phi), math.sin(phi) * math.sin(theta)))
                st.append((float(s) / segments, 1.0 - float(r) / rings))
        points.append((0.0, -1.0, 0.0))
        st.append((0.5, 0.0))
        south = len(points) - 1
        counts, indices = [], []
        for s in range(segments):
            counts.append(3)
            indices += [0, 1 + (s + 1) % segments, 1 + s]
        for r in range(rings - 2):
            top = 1 + r * segments
            for s in range(segments):
                n = (s + 1) % segments
                counts.append(4)
                indices += [top + s, top + n, top + segments + n, top + segments + s]
        last = 1 + (rings - 2) * segments
        for s in range(segments):
            counts.append(3)
            indices += [last + s, last + (s + 1) % segments, south]
        return points, counts, indices, st

    def write_scene():
        """A scene that layers the fixture under a sphere bound to its material, so the viewer has
        geometry to shade. The fixture itself has none. Storm samples the material's image black
        on a mesh without st, which left the sphere solid black."""
        points, counts, indices, st = sphere_mesh()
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
    def Mesh "Ball" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = %s
        int[] faceVertexIndices = %s
        point3f[] points = %s
        normal3f[] normals = %s (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st = %s (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = <%s>
    }
}
""" % (fixture, counts, indices, points, points, st, MATERIAL))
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
        mix = find(edit, MIX_NODE)
        require(mix is not None, "the network has a %s" % MIX_NODE)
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

    def show_controls(panel):
        for tabs in panel.findChildren(QTabWidget):
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == "Controls":
                    tabs.setCurrentIndex(i)
                    QApplication.processEvents()
                    return True
        return False

    def show_whole_graph(graph):
        """Makes the graph's tab current, enlarges its pane and fits every node into view. Returns
        what gf.restore_graph_pane() needs to put the layout back."""
        require(sg.show_view(app, graph), "the graph is shown")
        saved = gf.enlarge_graph_pane(graph)
        app.clearSelection()
        QMetaObject.invokeMethod(graph, "centerOnAllNodes")
        QApplication.processEvents()
        return saved

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def viewer_crop():
        v = scene_view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def sphere_shaded():
        """True once most of a patch at the view's centre differs from the background at its
        corner: a wireframe box leaves the patch mostly background."""
        v = scene_view()
        crop = viewer_crop()
        if crop is None or not (v.property("natronSceneSynced") and v.property("natronSceneShown")):
            return False
        bg = crop.pixelColor(4, 4)
        cx, cy = crop.width() // 2, crop.height() // 2
        differing = total = 0
        for dx in range(-40, 41, 4):
            for dy in range(-40, 41, 4):
                c = crop.pixelColor(cx + dx, cy + dy)
                total += 1
                if abs(c.red() - bg.red()) + abs(c.green() - bg.green()) + abs(c.blue() - bg.blue()) > 40:
                    differing += 1
        return differing >= 0.9 * total

    def frame_sphere():
        v = scene_view()
        require(v is not None, "the scene view is shown")
        v.setProperty("natronSceneFramedBounds", None)
        v.window().activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_F)
        QApplication.processEvents()
        ok = yield ("until", lambda: scene_view().property("natronSceneFramedBounds") is not None, POLL_TIMEOUT_S)
        require(ok, "the scene view frames the scene")
        ok = yield ("until", sphere_shaded, POLL_TIMEOUT_S)
        check(ok, "the sphere is drawn shaded at the centre of the viewer")
        yield ("sleep", SETTLE_MS)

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
        # The default draws the file's top-level prims as boxes, which leaves no shading to see.
        read.getParam("initialDraw").setValue(3)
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
        graph_viewers = viewers_in(edit)
        check(len(graph_viewers) == 1, "the node's graph holds one Viewer (%r)" % graph_viewers)
        check(len(viewers_in(group)) == 1, "the loaded Group holds one Viewer (%r)" % viewers_in(group))
        mix, value, source = network_values(edit)
        check(abs(value - LOADED_MIX) < 1e-4 and source == LOADED_SOURCE_NODE,
              "the network holds the loaded mix and fg (%r, %r)" % (value, source))
        check_flow(edit, "the node's graph")
        check_flow(group, "the NodeGraphs Group")
        stage = material_stage(app, edit_name, 1)
        check_stage(stage, LOADED_MIX, LOADED_SOURCE, "loaded")
        yield from open_panel(edit)
        panel = panel_of(edit)
        check(show_controls(panel), "the panel's Controls tab is shown")
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_panel.png")

        gt.section("dive")
        graph = yield from pg.show_builder(app, edit)
        require(graph is not None, "the node's graph is shown")
        saved = show_whole_graph(graph)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_network.png")
        gf.restore_graph_pane(saved)
        dive(graph, pg.full_name(edit, group))
        ok = yield ("until", lambda: sg.graph_of(group) is not None, POLL_TIMEOUT_S)
        require(ok, "Shift and double-click on the Group opens its graph")
        inside = sg.graph_of(group)
        require(sg.show_view(app, inside), "the Group's graph is shown")
        saved = show_whole_graph(inside)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_inside_loaded.png")
        gf.restore_graph_pane(saved)

        gt.section("edit")
        mix, _, _ = network_values(edit)
        mix.getParam("mix").setValue(EDITED_MIX)
        yield ("sleep", SETTLE_MS)
        stage = material_stage(app, edit_name, 2)
        value, fg = stage_values(stage)
        check(abs(value - EDITED_MIX) < 1e-4, "the edited value reaches the stage (%r)" % value)
        check(fg == LOADED_SOURCE, "the link is still the loaded one (%r)" % fg)

        gt.section("rewire")
        glossy = find(edit, EDITED_SOURCE_NODE)
        require(glossy is not None, "the Group holds the Glossy")
        # connectInput() refuses an input that is already connected.
        mix.disconnectInput(sg.input_index(mix, "fg"))
        sg.connect(glossy, "out", mix, "fg")
        yield ("sleep", SETTLE_MS)
        check(sg.input_source(mix, "fg") == EDITED_SOURCE_NODE, "the Mix's fg reads the Glossy")
        stage = material_stage(app, edit_name, 3)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "edited")
        saved = show_whole_graph(inside)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_edit_material_inside.png")
        gf.restore_graph_pane(saved)

        gt.section("save and reload")
        path = os.path.join(os.path.abspath(gt.OUT), "usd_edit_material.ntpz")
        host, edit = yield from pg.save_and_reload(app, path, edit_name)
        mix, value, source = network_values(edit)
        check(abs(value - EDITED_MIX) < 1e-4 and source == EDITED_SOURCE_NODE,
              "the reloaded network keeps the edits (%r, %r)" % (value, source))
        check(str(edit.getParam("materialPath").getValue()) == MATERIAL, "the reloaded node keeps Material Path")
        stage = material_stage(host, edit_name, 4)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "reloaded")

        gt.section("load again")
        loaded = edit.loadMaterial(False)
        check(loaded, "Load again goes through (%s)" % edit.getMaterialLoadReport())
        yield ("sleep", SETTLE_MS)
        mix, value, source = network_values(edit)
        check(abs(value - EDITED_MIX) < 1e-4 and source == EDITED_SOURCE_NODE,
              "the edits survive Load (%r, %r)" % (value, source))
        stage = material_stage(host, edit_name, 5)
        check_stage(stage, EDITED_MIX, EDITED_SOURCE, "reloaded and loaded")

        gt.section("reset")
        reset = edit.resetMaterialToScene()
        check(reset, "Reset To Scene goes through (%s)" % edit.getMaterialLoadReport())
        yield ("sleep", SETTLE_MS)
        mix, value, source = network_values(edit)
        check(abs(value - LOADED_MIX) < 1e-4 and source == LOADED_SOURCE_NODE,
              "the edits are gone from the network (%r, %r)" % (value, source))
        stage = material_stage(host, edit_name, 6)
        check_stage(stage, LOADED_MIX, LOADED_SOURCE, "reset")
        check(viewers_in(edit) == graph_viewers, "Reset To Scene keeps the node's Viewer (%r)" % viewers_in(edit))
        gt.close_all_panels()
        yield from frame_sphere()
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
