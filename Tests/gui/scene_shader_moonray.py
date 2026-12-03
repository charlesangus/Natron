"""
Edits inside a USDMaterialBuilder restart MoonRay in the scene view and show there, with no stale
network left in the delegate.

USDRead1 reads Tests/fixtures/scene-moonray-shaders.usda, a tilted grid lit by a distant light.
USDMaterialBuilder1 makes /Looks/Shader: a DwaBaseMaterial on its MoonRay Surface terminal, and two
checkerboard maps, one all green and one all red, not yet connected. USDAssignMaterial1 binds it to
/World/Plane and feeds Viewer1. Then:
  - pick MoonRay from the view's context menu; the plane shows red, the material's albedo;
  - set the material's Albedo knob to blue: the plane turns blue;
  - connect the green checkerboard's output to the material's Albedo: the plane turns green;
  - rewire the Albedo to the red checkerboard: the plane turns red;
  - disconnect it again: the plane is blue once more, so the delegate dropped the connection.
Each edit, made with nothing touched in the view, must move the view's restart count. A build
without MoonRay is reported as SKIP.

The project format is small: every image lives in /dev/shm while a delegate may read it.

Screenshots, one file each, with a _viewer.png crop of the scene view beside each:
scene_shader_moonray_red.png, scene_shader_moonray_blue.png, scene_shader_moonray_green.png,
scene_shader_moonray_rewired.png and scene_shader_moonray_unwired.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 90.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
MOONRAY_ID = "HdMoonrayRendererPlugin"
FIXTURE = os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "fixtures", "scene-moonray-shaders.usda")
MATERIAL = "/Looks/Shader"
PLANE = "/World/Plane"

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, widgets_of

    import shader_graph_util as sg

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    app.addFormat("shaderMoonRay 256x256")
    project_format = app.getProjectParam("outputFormat")
    format_options = list(project_format.getOptions())
    project_format.setValue(next((i for i, o in enumerate(format_options) if "shaderMoonRay" in str(o)), len(format_options) - 1))

    read = make("USDRead", 0, 0)
    # Geometry, not the default BBox: a MoonRay view leaves boxed prims out of its frame.
    read.getParam("initialDraw").setValue(3)
    read.getParam("filename").setValue(FIXTURE)
    builder = make("USDMaterialBuilder", 200, 0)
    builder.getParam("primPath").setValue(MATERIAL)
    assign = make("USDAssignMaterial", 0, 150)
    assign.getParam("primPattern").setValue(PLANE)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 300)

    outputs = [n for n in builder.getChildren() if n.getPluginID() == "ShaderOutput"]
    require(len(outputs) == 1, "the builder holds one Output node")
    output = outputs[0]
    material = sg.create(app, "DwaBaseMaterial", -300, 0, builder)
    green = sg.create(app, "CheckerboardMap", -600, 0, builder)
    red = sg.create(app, "CheckerboardMap", -600, 150, builder)
    ports = list(output.getPorts())
    require("moonray_surface" in ports, "the Output has a moonray_surface terminal")
    require(output.connectInput(ports.index("moonray_surface"), material), "connect the material to the MoonRay Surface terminal")
    albedo = material.getParam("albedo")
    require(albedo is not None, "the material has an albedo parameter")
    albedo.set(0.8, 0.0, 0.0, 1.0)
    for checker, colour in ((green, (0.0, 0.8, 0.0, 1.0)), (red, (0.8, 0.0, 0.0, 1.0))):
        for name in ("color_A", "color_B"):
            param = checker.getParam(name)
            require(param is not None, "the checkerboard has a %s parameter" % name)
            param.set(*colour)

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def centre_samples():
        """Colours on a 7x7 grid 48 px across around the view centre, so one stray overlay line does
        not decide the colour."""
        v = view()
        if v is None:
            return []
        QApplication.processEvents()
        centre = v.mapToGlobal(v.rect().center())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        samples = []
        for dy in range(-24, 25, 8):
            for dx in range(-24, 25, 8):
                c = image.pixelColor(centre.x() + dx, centre.y() + dy)
                samples.append((c.red(), c.green(), c.blue()))
        return samples

    def centre_colour():
        samples = centre_samples()
        if not samples:
            return None
        return tuple(sorted(c[i] for c in samples)[len(samples) // 2] for i in range(3))

    def dominated_by(channel):
        samples = centre_samples()
        if not samples:
            return False
        hits = 0
        for c in samples:
            others = [c[i] for i in range(3) if i != channel]
            if c[channel] > 30 and all(c[channel] > 2 * o for o in others):
                hits += 1
        return hits * 4 >= len(samples) * 3

    def save_shots(name):
        shot(name + ".png")
        v = view()
        if v is None:
            return
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        path = os.path.join(OUT, name + "_viewer.png")
        image.copy(top_left.x(), top_left.y(), v.width(), v.height()).save(path)
        report("SHOT " + path)

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            guis[0].activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def post_context_menu(v, state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, post)

    def open_renderer_submenu(state):
        activate_main_window()
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            return None
        menu = popup()
        _held.append(menu)
        found = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
        if not found:
            return None
        _held.append(found[0])
        sub = found[0].menu()
        _held.append(sub)
        menu.setActiveAction(found[0])
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        return sub

    def finish_menu(state):
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)

    def edit_shows(label, edit, channel, shot_name):
        """Makes edit with nothing touched in the view; the plane must come to be dominated by
        channel and the view's refinement must have restarted."""
        restarts = prop("natronSceneRestartCount")
        edit()
        ok = yield ("until", lambda: scene_drawn() and dominated_by(channel), POLL_TIMEOUT_S)
        check(ok, "%s shows in MoonRay (%r, error %r, builder %r)"
              % (label, centre_colour(), prop("natronSceneError"), builder.getPersistentMessage()))
        check(prop("natronSceneRestartCount") > restarts,
              "%s restarted the refinement (%r, was %r)" % (label, prop("natronSceneRestartCount"), restarts))
        yield ("sleep", SETTLE_MS)
        save_shots(shot_name)

    def rewire_to_red():
        # connectInput() refuses an input that is already connected.
        material.disconnectInput(sg.input_index(material, "albedo"))
        sg.connect(red, "out", material, "albedo")

    def steps():
        require(assign.connectInput(0, read), "connect USDRead1 to the assign's Scene input")
        require(assign.connectInput(1, builder), "connect the builder to the assign's Material input")
        require(viewer.connectInput(0, assign), "connect the Viewer to the assign")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the plane")

        state = {}
        sub = yield from open_renderer_submenu(state)
        require(sub is not None, "the context menu has a Renderer submenu")
        found = [a for a in sub.actions() if a.text().replace("&", "").lower().startswith("moonray")]
        if not found or not found[0].isEnabled() or "unavailable" in found[0].text():
            yield from finish_menu(state)
            report("SKIP MoonRay is not available in this build")
            return
        found[0].trigger()
        yield from finish_menu(state)
        ok = yield ("until", lambda: prop("natronSceneRenderer") == MOONRAY_ID, POLL_TIMEOUT_S)
        require(ok, "picking MoonRay switches the view (%r)" % prop("natronSceneRenderer"))
        check(not prop("natronSceneRendererError"), "no renderer error (%r)" % prop("natronSceneRendererError"))

        ok = yield ("until", lambda: scene_drawn() and dominated_by(0), POLL_TIMEOUT_S)
        check(ok, "MoonRay shows the plane red (%r, error %r)" % (centre_colour(), prop("natronSceneError")))
        yield ("sleep", SETTLE_MS)
        save_shots("scene_shader_moonray_red")

        yield from edit_shows("setting the material's Albedo to blue", lambda: albedo.set(0.0, 0.0, 0.8, 1.0), 2,
                              "scene_shader_moonray_blue")
        yield from edit_shows("connecting the green checkerboard to the material's Albedo",
                              lambda: sg.connect(green, "out", material, "albedo"), 1, "scene_shader_moonray_green")
        yield from edit_shows("rewiring the Albedo to the red checkerboard", rewire_to_red, 0,
                              "scene_shader_moonray_rewired")
        yield from edit_shows("disconnecting the checkerboard",
                              lambda: material.disconnectInput(sg.input_index(material, "albedo")), 2,
                              "scene_shader_moonray_unwired")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
