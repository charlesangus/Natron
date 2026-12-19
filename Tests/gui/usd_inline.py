"""USDInline adds a layer of usda text over its input scene.

Graph: USDSphere1 -> USDInline1 -> Viewer, and a USDWrite that flattens USDInline1 to read the composed stage.
 1. An over on the sphere and a def of a new prim compose: the flattened stage has the new prim, the
    text's attribute on the sphere and the sphere's own points.
 2. With the project saved next to a sublayer file, a relative sublayer in the text resolves against
    the project directory, and the text survives saving and reopening the project.
 3. A syntax error on line 3 fails the node with an error led by "line 3: ", shown in its settings panel.
 4. Fixing the text clears the error.

Screenshots: m569-inline-error.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_inline.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
SETTLE_MS = 800
PANEL_SETTLE_MS = 1500
STARTUP_TIMEOUT_S = 60.0
PROJECT_NAME = "usd-inline.ntpz"
SUBLAYER_NAME = "m569-sub.usda"
BAD_TEXT = '#usda 1.0\ndef Xform "Broken" {\n    this is not usda\n}\n'

try:
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QPlainTextEdit, QTabBar, QTextEdit
    from pxr import Usd, UsdGeom

    import guitest as gt
    from guitest import (OUT, check, class_name, close_all_panels, plugin_problem, report, require, run, section,
                         widgets_of)

    work_dir = os.path.join(OUT, "usd-inline")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    with open(os.path.join(work_dir, SUBLAYER_NAME), "w") as f:
        f.write('#usda 1.0\ndef Xform "FromSub" {\n}\n')

    counter = [0]

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def over_sphere(sphere_name, extra=""):
        return ('#usda 1.0\n'
                + extra
                + 'over "%s" {\n    uniform bool doubleSided = 1\n    double m569:value = 5\n}\n' % sphere_name
                + 'def Xform "Added" {\n    def Cube "Box" {\n    }\n}\n')

    def flattened(source, writer, owner=None):
        """Writes source flattened through writer to a fresh .usda and opens it, or returns None."""
        counter[0] += 1
        path = os.path.join(work_dir, "probe%d.usda" % counter[0])
        writer.disconnectInput(0)
        require(writer.connectInput(0, source), "connect the writer to %s" % source.getLabel())
        writer.getParam("filename").setValue(path)
        writer.getParam("exportMode").setValue(2)
        (owner or app).renderBlocking(writer, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def check_composed(stage, sphere_name, what):
        check(stage is not None, "%s: the flattened stage opens" % what)
        if stage is None:
            return
        check(UsdGeom.Cube(stage.GetPrimAtPath("/Added/Box")).GetPrim().IsValid(), "%s: the text's /Added/Box is defined" % what)
        sphere = stage.GetPrimAtPath("/" + sphere_name)
        check(sphere.IsValid(), "%s: the input's sphere is kept" % what)
        if not sphere.IsValid():
            return
        value = sphere.GetAttribute("m569:value").Get()
        check(value == 5.0, "%s: the text's m569:value is 5 on the sphere (got %r)" % (what, value))
        points = UsdGeom.Mesh(sphere).GetPointsAttr().Get(1)
        check(points is not None and len(points) > 0, "%s: the sphere's points are untouched" % what)

    def graph_view():
        graphs = widgets_of("NodeGraph")
        views = [v for v in graphs if v.isVisible()]
        if views:
            return views[0]
        # A finished render (renderBlocking) leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = graph.parentWidget()
            while pane is not None and class_name(pane) != "TabWidget":
                pane = pane.parentWidget()
            bars = pane.findChildren(QTabBar) if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        # showSelectedNodeSettingsPanel does not need the graph on screen, so any NodeGraph will do.
        return graphs[0] if graphs else None

    def panel_of(node):
        # A docked panel has no window title; its name field holds the node's label.
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def panel_texts(node):
        panel = panel_of(node)
        if panel is None:
            return []
        texts = [w.text() for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel)]
        texts += [w.toPlainText() for w in panel.findChildren(QTextEdit) + panel.findChildren(QPlainTextEdit)]
        return texts

    def open_settings_panel(owner, node):
        """Steps that open node's settings panel; returns whether it opened.
        showSelectedNodeSettingsPanel does nothing unless the node is the only selected node."""
        for attempt in range(2):
            close_all_panels()
            yield ("sleep", 300)
            owner.clearSelection()
            guis = [w for w in widgets_of("Gui") if w.isVisible()]
            if guis:
                guis[0].activateWindow()
                guis[0].raise_()
            owner.selectNode(node, True)
            QApplication.processEvents()
            view = graph_view()
            invoked = view is not None and QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            if not invoked:
                report("NOTE showSelectedNodeSettingsPanel was not invoked (attempt %d)" % (attempt + 1))
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                yield ("sleep", PANEL_SETTLE_MS)
                return True
        return False

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")

        sphere = make("USDSphere", 0, 0)
        inline = make("USDInline", 0, 150)
        writer = make("USDWrite", 300, 150)
        require(inline.connectInput(0, sphere), "connect the sphere to USDInline")
        require(viewer.connectInput(0, inline), "view USDInline")
        sphere_name = sphere.getScriptName()
        inline_name = inline.getScriptName()
        writer_name = writer.getScriptName()

        section("text composes over the input")
        source = param(inline, "usdSource")
        check(source.getLabel() == "USD Source", "the knob is labelled USD Source (got %r)" % source.getLabel())
        source.setValue(over_sphere(sphere_name))
        yield ("sleep", SETTLE_MS)
        check(gt.node_error(inline) == "", "valid text shows no error (%r)" % gt.node_error(inline))
        check_composed(flattened(inline, writer), sphere_name, "text")

        section("relative sublayer and save/reload")
        path = os.path.join(work_dir, PROJECT_NAME)
        require(app.saveProjectAs(path), "save the project to " + path)
        text = over_sphere(sphere_name, '(\n    subLayers = [@./%s@]\n)\n' % SUBLAYER_NAME)
        param(inline, "usdSource").setValue(text)
        yield ("sleep", SETTLE_MS)
        stage = flattened(inline, writer)
        check(stage is not None and stage.GetPrimAtPath("/FromSub").IsValid(),
              "the relative sublayer resolves against the project directory")
        require(app.saveProjectAs(path), "save the project again")
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reopen " + path)
        ok = yield ("until", lambda: reloaded.getNode(inline_name) is not None, POLL_TIMEOUT_S)
        require(ok, "USDInline is back after reopening")
        yield ("sleep", 2 * SETTLE_MS)
        inline = reloaded.getNode(inline_name)
        writer = reloaded.getNode(writer_name)
        require(writer is not None, "the USDWrite is back after reopening")
        check(param(inline, "usdSource").getValue() == text, "the text survives the reload")
        stage = flattened(inline, writer, reloaded)
        check_composed(stage, sphere_name, "reloaded")
        check(stage is not None and stage.GetPrimAtPath("/FromSub").IsValid(), "the sublayer resolves after the reload")

        section("syntax error")
        param(inline, "usdSource").setValue(BAD_TEXT)
        ok = yield ("until", lambda: gt.node_error(inline).startswith("line 3: "), POLL_TIMEOUT_S)
        check(ok, "the error is led by the line it names (%r)" % gt.node_error(inline))
        opened = yield from open_settings_panel(reloaded, inline)
        check(opened, "USDInline's settings panel opens")
        check(any("this is not usda" in t for t in panel_texts(inline)), "the panel shows the text")
        gt.shot("m569-inline-error.png")

        section("fixed")
        param(inline, "usdSource").setValue(over_sphere(sphere_name))
        ok = yield ("until", lambda: gt.node_error(inline) == "", POLL_TIMEOUT_S)
        check(ok, "fixing the text clears the error (%r)" % gt.node_error(inline))
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
