"""A GUI test of promoting a shader parameter to a USD Material Builder's panel. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m352-gui/promote GUI_TEST_TIMEOUT=300 \
        Tests/gui/run-gui-test.sh Tests/gui/material_builder_promote.py <AppImage or build/fast/App/Natron>'

A Principled BSDF's roughness is promoted to a builder parameter and a DwaBaseMaterial's roughness
is connected to the same parameter. The value is edited on the builder, the project is saved and
reloaded, and the builder's flattened stage must hold one material interface input with the edited
value that both shaders' roughness inputs connect to, with no value of their own.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 280
SETTLE_MS = 500
LOAD_TIMEOUT_S = 30.0
BUILDER = "USDMaterialBuilder"
BSDF = "cycles_principled_bsdf"
DWA = "DwaBaseMaterial"
PARAM = "roughness"
PRIM = "/Wood"
VALUE = 0.73

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QMetaObject
    from pxr import Sdf, Usd, UsdShade

    import guitest as gt
    from guitest import check, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    work_dir = os.path.join(gt.OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def create(context, plugin_id, x, y, group=None):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = context.createNode(plugin_id, -1, group, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def connect_port(shader, output, port):
        ports = list(output.getPorts())
        require(port in ports, "the Output has a %s terminal" % port)
        return output.connectInput(ports.index(port), shader)

    def output_of(builder):
        found = [n for n in builder.getChildren() if n.getPluginID() == "ShaderOutput"]
        return found[0] if len(found) == 1 else None

    def read_stage(context, builder, name):
        """Flattens builder's output through a probe writer to a fresh .usda and opens it."""
        path = os.path.join(work_dir, name + ".usda")
        probe = create(context, "USDWrite", 300, 0)
        require(probe.connectInput(0, builder), "connect the probe writer to the builder")
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        context.renderBlocking(probe, 1, 1)
        probe.destroy()
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def check_promoted(stage, label, shaders):
        """shaders: (renderer, script name) of each shader whose roughness reads the parameter."""
        material = UsdShade.Material(stage.GetPrimAtPath(PRIM))
        require(bool(material), "%s: the stage has the material at %s" % (label, PRIM))
        interface = material.GetInput(PARAM)
        if not check(interface.GetAttr().IsValid(), "%s: the material has an interface input %s" % (label, PARAM)):
            return
        value = interface.Get()
        check(value is not None and abs(value - VALUE) < 1e-6,
              "%s: the interface input holds the builder's value %r (got %r)" % (label, VALUE, value))
        for renderer, shader in shaders:
            path = "%s/%s/%s" % (PRIM, renderer, shader)
            prim = stage.GetPrimAtPath(Sdf.Path(path))
            if not check(prim.IsValid(), "%s: the stage has the shader %s" % (label, path)):
                continue
            shader_input = UsdShade.Shader(prim).GetInput(PARAM)
            if not check(shader_input.GetAttr().IsValid(), "%s: %s has a %s input" % (label, shader, PARAM)):
                continue
            source = shader_input.GetConnectedSource()
            connected = bool(source) and source[0].GetPrim() == material.GetPrim() and source[1] == PARAM
            check(connected, "%s: %s.%s connects to the material's %s" % (label, shader, PARAM, PARAM))
            check(not shader_input.GetAttr().HasAuthoredValue(),
                  "%s: %s.%s has no value of its own" % (label, shader, PARAM))

    def main():
        gt.section("build")
        builder = create(app, BUILDER, 0, 0)
        builder.getParam("primPath").setValue(PRIM)
        output = output_of(builder)
        require(output is not None, "a new builder holds one Output")
        bsdf = create(app, BSDF, -400, -100, builder)
        dwa = create(app, DWA, -400, 100, builder)
        check(connect_port(bsdf, output, "cycles_surface"), "connect the BSDF to cycles_surface")
        check(connect_port(dwa, output, "moonray_surface"), "connect the DwaBaseMaterial to moonray_surface")
        yield ("sleep", SETTLE_MS)

        gt.section("promote")
        inner = bsdf.getParam(PARAM)
        promoted = builder.createDoubleParam(PARAM, "Roughness")
        require(promoted is not None, "create the builder's %s parameter" % PARAM)
        promoted.setValue(inner.getValue())
        builder.refreshUserParamsGUI()
        check(promoted.setAsAlias(inner), "promote the BSDF's %s to the builder" % PARAM)
        check(promoted.setAsAlias(dwa.getParam(PARAM)), "connect the DwaBaseMaterial's %s to the same parameter" % PARAM)

        gt.section("edit")
        promoted.setValue(VALUE)
        yield ("sleep", SETTLE_MS)
        check(abs(bsdf.getParam(PARAM).getValue() - VALUE) < 1e-6, "the BSDF's %s follows the builder" % PARAM)
        check(abs(dwa.getParam(PARAM).getValue() - VALUE) < 1e-6, "the DwaBaseMaterial's %s follows the builder" % PARAM)
        stage = read_stage(app, builder, "before")
        require(stage is not None, "the builder flattens to a stage")
        shaders = (("cycles", bsdf.getScriptName()), ("moonray", dwa.getScriptName()))
        check_promoted(stage, "before saving", shaders)

        gt.section("reload")
        builder_name = builder.getScriptName()
        path = os.path.join(work_dir, "promote.ntpz")
        gt.close_all_panels()
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reload " + path)
        ok = yield ("until", lambda: reloaded.getNode(builder_name) is not None, LOAD_TIMEOUT_S)
        require(ok, "the builder is back after loading")
        yield ("sleep", SETTLE_MS)
        gui = NatronGui.natron.getGuiInstance(reloaded.getAppID())
        builder = reloaded.getNode(builder_name)
        children = sorted(n.getPluginID() for n in builder.getChildren())
        check(children == sorted([BSDF, DWA, "ShaderOutput"]), "the loaded builder holds what was saved (got %r)" % children)
        param = builder.getParam(PARAM)
        check(param is not None and abs(param.getValue() - VALUE) < 1e-6,
              "the builder's %s is back with its value" % PARAM)
        stage = read_stage(gui, builder, "after")
        require(stage is not None, "the loaded builder flattens to a stage")
        check_promoted(stage, "after reloading", shaders)

        gui.selectNode(builder, True)
        graphs = [w for w in gt.widgets_of("NodeGraph") if not w.objectName() and w.isVisible()]
        if check(bool(graphs), "the root graph is shown"):
            QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")
        yield ("sleep", SETTLE_MS)
        gt.shot("material_builder_promote.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(main())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
