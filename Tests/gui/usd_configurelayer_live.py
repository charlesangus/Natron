"""USDConfigureLayer's explicit Up Axis and Meters Per Unit act live: the node warns that they differ
from the project's, a USDWrite below it writes them on the root file, and the toggles and values
survive saving and reopening the project.

Graph: USDSphere -> USDConfigureLayer -> USDWrite, at 1920x1080. Up Axis is set to the axis the
project does not use and Meters Per Unit to 0.5; editing either turns its toggle on.

The viewer-side stage's root metadata has no reader in the existing scripts, so the written file is
the check of what the scene carries.

Checks:
 1. Editing Up Axis and Meters Per Unit turns their toggles on; the other toggles stay off.
 2. The node's warning names the up axis and the meters per unit and says nothing is converted.
 3. The rendered root file has the node's upAxis and metersPerUnit, not the project's.
 4. After saving, resetting and reopening the project, the values and toggles are back and a
    render writes the same metadata.

Screenshots: usd_configurelayer_live_panel.png (the node's settings panel with the warning).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
LOAD_TIMEOUT_S = 60.0
SETTLE_MS = 800
METERS_PER_UNIT = 0.5

try:
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QLabel, QLineEdit
    from pxr import Sdf

    import guitest as gt
    import shader_graph_util as sg
    from guitest import check, node_error, plugin_problem, report, require, run

    out_dir = os.path.join(gt.OUT, "work", "configurelayer-live-%d" % int(time.time() * 1000))
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    project_path = os.path.join(out_dir, "live.ntpz")

    # A child wrapper dies with a temporary parent wrapper, so every widget found is kept here.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def set_choice(p, entry_id):
        for i in range(p.getNumOptions()):
            if p.getOption(i) == entry_id:
                p.setValue(i)
                return True
        return False

    project_axis_param = app.getProjectParam("upAxis")
    require(project_axis_param is not None, "the project has an upAxis knob")
    project_axis = "Z" if project_axis_param.getValue() == 1 else "Y"
    other_axis = "Y" if project_axis == "Z" else "Z"

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 400)

    sphere = make("USDSphere", 0, 0)
    configure = make("USDConfigureLayer", 0, 100)
    writer = make("USDWrite", 0, 200)
    require(configure.connectInput(0, sphere), "connect USDSphere to USDConfigureLayer")
    require(writer.connectInput(0, configure), "connect USDConfigureLayer to USDWrite")
    configure_name = configure.getScriptName()
    writer_name = writer.getScriptName()
    require(set_choice(param(writer, "exportMode"), "layered"), "Export Mode offers layered")

    def view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settings_panel(node):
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
        root = sg.show_root_graph(app)
        require(root is not None, "the main graph is shown")
        app.selectNode(node, True)
        QMetaObject.invokeMethod(root, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: settings_panel(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open %s's settings panel" % node.getLabel())

    def root_metadata(path):
        layer = Sdf.Layer.FindOrOpen(path)
        require(layer is not None, "the written file opens: " + path)
        root = layer.pseudoRoot
        axis = root.GetInfo("upAxis") if root.HasInfo("upAxis") else None
        meters = root.GetInfo("metersPerUnit") if root.HasInfo("metersPerUnit") else None
        return axis, meters

    def render_to(name):
        path = os.path.join(out_dir, name)
        current = app.getNode(writer_name)
        current.getParam("filename").setValue(path)
        app.renderBlocking(current, 1, 1)
        require(os.path.isfile(path), "the render wrote " + path)
        return path

    def check_written(path, label):
        axis, meters = root_metadata(path)
        check(axis == other_axis, "%s: upAxis is the node's %s, not the project's %s (%r)" % (label, other_axis, project_axis, axis))
        check(meters is not None and abs(meters - METERS_PER_UNIT) < 1e-9,
              "%s: metersPerUnit is the node's %g (%r)" % (label, METERS_PER_UNIT, meters))

    def steps():
        # 1. Editing turns the toggles on.
        check(not param(configure, "upAxisAuthored").getValue(), "Up Axis is off before it is edited")
        check(not param(configure, "metersPerUnitAuthored").getValue(), "Meters Per Unit is off before it is edited")
        require(set_choice(param(configure, "upAxis"), other_axis), "Up Axis offers " + other_axis)
        param(configure, "metersPerUnit").setValue(METERS_PER_UNIT)
        check(param(configure, "upAxisAuthored").getValue(), "editing Up Axis turns its toggle on")
        check(param(configure, "metersPerUnitAuthored").getValue(), "editing Meters Per Unit turns its toggle on")
        check(not param(configure, "defaultPrimAuthored").getValue() and not param(configure, "commentAuthored").getValue(),
              "the fields that were not edited stay off")

        # 2. The warning.
        require(viewer.connectInput(0, writer), "connect the Viewer to USDWrite")
        ok = yield ("until", lambda: "nothing is converted" in node_error(configure), POLL_TIMEOUT_S)
        text = node_error(configure)
        report("NOTE warning %r" % text)
        check(ok, "the node warns that nothing is converted (%r)" % text)
        check("Layer says %s-up; the project is %s-up" % (other_axis, project_axis) in text, "the warning names both up axes")
        check("meters per unit" in text, "the warning names the meters per unit")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene draws with the explicit metadata")
        yield ("sleep", SETTLE_MS)

        yield from open_panel(configure)
        yield ("sleep", SETTLE_MS)
        gt.shot("usd_configurelayer_live_panel.png")

        # 3. The written file.
        check_written(render_to("first.usda"), "first render")

        # 4. Save and reopen.
        require(app.saveProjectAs(project_path), "save the project to " + project_path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        require(app.loadProject(project_path) is not None, "reopen " + project_path)
        ok = yield ("until", lambda: app.getNode(configure_name) is not None and app.getNode(writer_name) is not None,
                    LOAD_TIMEOUT_S)
        require(ok, "the saved nodes are back after reopening")
        yield ("sleep", SETTLE_MS)
        loaded = app.getNode(configure_name)
        check(loaded.getParam("upAxisAuthored").getValue(), "the Up Axis toggle is still on")
        check(loaded.getParam("metersPerUnitAuthored").getValue(), "the Meters Per Unit toggle is still on")
        loaded_axis = loaded.getParam("upAxis")
        check(loaded_axis.getOption(loaded_axis.getValue()) == other_axis, "Up Axis is still %s" % other_axis)
        check(abs(loaded.getParam("metersPerUnit").getValue() - METERS_PER_UNIT) < 1e-9, "Meters Per Unit is still %g" % METERS_PER_UNIT)
        check(not loaded.getParam("defaultPrimAuthored").getValue(), "the Default Prim toggle is still off")
        check_written(render_to("reloaded.usda"), "after reopening")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
