"""USDConfigurePrim authors the prim metadata of the fields whose toggle is on.

Graph: USDCube1 -> USDConfigurePrim1 -> Viewer1, and a flattening USDWrite off the configure node to read the
composed stage.
 1. Editing Kind and Hidden turns their toggles on and leaves the others off; restoring a value to its default
    turns its toggle off again.
 2. The composed stage carries kind and hidden on the cube.
 3. The toggles and values survive saving and reopening the project.

Screenshots: m564-configureprim-page.png (the node's properties page).

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_configureprim.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
SETTLE_MS = 800
STARTUP_TIMEOUT_S = 60.0
PROJECT_NAME = "usd-configureprim.ntpz"
PANEL_PAGE = "Controls"

try:
    import NatronEngine
    from PySide6.QtCore import Q_ARG, QMetaObject
    from PySide6.QtWidgets import QApplication, QLineEdit, QTabBar, QTabWidget
    from pxr import Usd

    import guitest as gt
    from guitest import OUT, check, plugin_problem, require, run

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

    def toggles(node, names):
        return dict((n, bool(param(node, n + "Authored").get())) for n in names)

    def panel_of(node):
        label = node.getLabel()
        for p in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not p.isVisible():
                    continue
                for le in p.findChildren(QLineEdit):
                    if gt.class_name(le) == "LineEdit" and le.text() == label:
                        return p
            except RuntimeError:
                continue
        return None

    def graph_view():
        graphs = gt.widgets_of("NodeGraph")
        for view in graphs:
            if view.isVisible():
                return view
        # A finished render leaves the Progress panel current in the node graph's pane.
        for graph in graphs:
            pane = graph.parentWidget()
            while pane is not None and gt.class_name(pane) != "TabWidget":
                pane = pane.parentWidget()
            bars = pane.findChildren(QTabBar) if pane is not None else []
            for i in range(bars[0].count() if bars else 0):
                QMetaObject.invokeMethod(pane, "makeCurrentTab", Q_ARG(int, i))
                QApplication.processEvents()
                if graph.isVisible():
                    return graph
        # showSelectedNodeSettingsPanel does not need the graph on screen, so any NodeGraph will do.
        return graphs[0] if graphs else None

    def open_panel(node):
        """Steps that open the node's panel; showSelectedNodeSettingsPanel does nothing unless the node is the only selected one."""
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            guis = [w for w in gt.widgets_of("Gui") if w.isVisible()]
            if guis:
                guis[0].activateWindow()
                guis[0].raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            view = graph_view()
            if view is not None:
                QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S / 2)
            if ok:
                return True
        return False

    def show_page(node, page_label):
        p = panel_of(node)
        if p is None:
            return False
        tab_widgets = p.findChildren(QTabWidget)
        for tabs in tab_widgets:
            for i in range(tabs.count()):
                if tabs.tabText(i).replace("&", "") == page_label:
                    tabs.setCurrentIndex(i)
                    QApplication.processEvents()
                    return True
        return not any(t.count() > 1 for t in tab_widgets)

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    def composed(source, writer):
        """The flattened stage a USDWrite makes of source."""
        writer.disconnectInput(0)
        require(writer.connectInput(0, source), "connect the writer to " + source.getLabel())
        path = os.path.join(work_dir, "configureprim-probe.usda")
        if os.path.isfile(path):
            os.remove(path)
        param(writer, "filename").setValue(path)
        param(writer, "exportMode").setValue(2)
        app.renderBlocking(writer, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()

        cube = make("USDCube", 0, 0)
        configure = make("USDConfigurePrim", 0, 150)
        writer = make("USDWrite", 300, 150)
        require(configure.connectInput(0, cube), "connect the cube to USDConfigurePrim")
        require(viewer.connectInput(0, configure), "view USDConfigurePrim")
        prim_path = "/" + str(param(cube, "primPath").getValue()).strip("/")
        param(configure, "primPattern").setValue(prim_path)
        script_name = configure.getScriptName()

        gt.section("toggles")
        fields = ("kind", "active", "instanceable", "hidden", "specifier", "assetIdentifier", "assetName",
                  "assetVersion", "assetDependencies")
        check(not any(toggles(configure, fields).values()), "every toggle starts off (%r)" % (toggles(configure, fields),))
        require(set_choice(param(configure, "kind"), "component"), "Kind offers Component")
        param(configure, "hidden").setValue(True)
        on = [n for n, v in toggles(configure, fields).items() if v]
        check(sorted(on) == ["hidden", "kind"], "editing Kind and Hidden turns on those toggles alone (got %r)" % (on,))
        param(configure, "kind").restoreDefaultValue()
        state = toggles(configure, fields)
        check(not state["kind"] and state["hidden"], "restoring Kind turns its toggle off and leaves Hidden's on (got %r)" % (state,))
        require(set_choice(param(configure, "kind"), "component"), "Kind is set to Component again")
        check(toggles(configure, fields)["kind"], "editing Kind again turns its toggle back on")

        yield ("sleep", SETTLE_MS)

        gt.section("composed stage")
        stage = composed(configure, writer)
        require(stage is not None, "the flattened stage is written")
        prim = stage.GetPrimAtPath(prim_path)
        require(prim and prim.IsValid(), "the stage has " + prim_path)
        check(prim.GetMetadata("kind") == "component", "the composed kind is component (got %r)" % (prim.GetMetadata("kind"),))
        check(bool(prim.IsHidden()), "the composed prim is hidden")
        check(prim.IsActive(), "active is untouched")
        check(not prim.HasMetadata("instanceable"), "instanceable is not authored")

        gt.section("page screenshot")
        opened = yield from open_panel(configure)
        require(opened, "the USDConfigurePrim panel opens")
        ok = yield ("until", lambda: show_page(configure, PANEL_PAGE), POLL_TIMEOUT_S)
        check(ok, "the panel shows the %s page" % PANEL_PAGE)
        yield ("sleep", SETTLE_MS)
        gt.shot("m564-configureprim-page.png")

        gt.section("save and reload")
        path = os.path.join(gt.OUT, PROJECT_NAME)
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        yield ("sleep", SETTLE_MS)
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reopen " + path)
        ok = yield ("until", lambda: reloaded.getNode(script_name) is not None, POLL_TIMEOUT_S)
        require(ok, "the node is back after reopening")
        yield ("sleep", 2 * SETTLE_MS)
        back = reloaded.getNode(script_name)
        state = toggles(back, fields)
        check(sorted(n for n, v in state.items() if v) == ["hidden", "kind"], "the toggles survive the load (got %r)" % (state,))
        check(back.getParam("kind").getOption(back.getParam("kind").get()) == "component", "Kind survives the load")
        check(bool(back.getParam("hidden").get()), "Hidden survives the load")
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
