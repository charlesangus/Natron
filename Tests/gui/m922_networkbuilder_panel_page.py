"""A GUI test that the properties panel of a NetworkBuilder node opens on its own Controls page, not
the Node page. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m922-gui GUI_TEST_TIMEOUT=200 \
        Tests/gui/run-gui-test.sh Tests/gui/m922_networkbuilder_panel_page.py <AppImage or build/fast/App/Natron>'

Checks, for a USDMaterialBuilder and a GeoKernelGraph:
  - the panel's current page tab is Controls;
  - the Node page is still one of the panel's tabs.

Shots: m922-usd-material-builder-panel.png and m922-geo-kernel-graph-panel.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 180
SETTLE_MS = 500
CONTROLS = "Controls"
NODE_PAGE = "Node"
BUILDERS = (("USDMaterialBuilder", "m922-usd-material-builder-panel.png"),
            ("GeoKernelGraph", "m922-geo-kernel-graph-panel.png"))

try:
    import faulthandler

    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QLabel, QLineEdit, QTabWidget

    import NatronGui
    import guitest as gt
    from guitest import check, require
    import shader_graph_util as sg

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child wrapper dies with a temporary parent wrapper, so every widget found is kept here.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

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
        return settings_panel(node)

    def page_tabs(panel):
        return [hold(t) for t in panel.findChildren(QTabWidget) if t.isVisible()]

    def current_page(panel):
        for tabs in page_tabs(panel):
            return tabs.tabText(tabs.currentIndex()).replace("&", "")
        return None

    def page_labels(panel):
        labels = []
        for tabs in page_tabs(panel):
            labels += [tabs.tabText(i).replace("&", "") for i in range(tabs.count())]
        return labels

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        gt.close_all_panels()

        y = -300
        for plugin_id, shot in BUILDERS:
            gt.section(plugin_id)
            node = sg.create(app, plugin_id, -400, y)
            y += 200
            root = sg.show_root_graph(app)
            require(root is not None, "the main graph is shown")
            ok = yield from sg.focus_graph(root)
            require(ok, "the main window is active")
            panel = yield from open_panel(node)
            yield ("sleep", SETTLE_MS)
            check(current_page(panel) == CONTROLS, "%s's panel opens on %s (got %r)" % (plugin_id, CONTROLS, current_page(panel)))
            check(NODE_PAGE in page_labels(panel), "%s's panel still has the %s page (%r)" % (plugin_id, NODE_PAGE, page_labels(panel)))
            gt.shot(shot)
            gt.close_all_panels()
            yield ("sleep", SETTLE_MS)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
