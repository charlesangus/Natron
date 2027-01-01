"""A GUI test of when the viewer tab of a USDMaterialBuilder's own Viewer shows. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/tab GUI_TEST_TIMEOUT=600 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_tab.py <AppImage or build/fast/App/Natron>'

Making twelve builders places no viewer tab and opens no graph tab. Opening one builder's graph
puts its Viewer's tab beside the main viewer's, current, showing a MaterialX checkerboard.
Closing the graph takes the tab out of every pane, its viewer hidden so nothing renders for it,
and the main viewer's tab is current again. After saving and loading the project the tab is in
a pane only while the graph is, and reopening the graph brings it back. Pressing 1 on a node in
the builder's graph connects the builder's Viewer, not Viewer1.

Shots: shader_view_tab_open.png and shader_view_tab_reloaded.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 580
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 20.0
RENDER_TIMEOUT_S = 25.0
BUILDERS = 12
CHECKER = "mtlx_checkerboard"
GRID = 7

try:
    import shiboken6
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QColor, QGuiApplication
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Wrappers PySide hands back from a pane's calls die with the pane's wrapper, so both are kept.
    _kept = []

    def address(w):
        return shiboken6.getCppPointer(w)[0]

    def panes(host):
        found = []
        for i in range(1, sg.MAX_PANES + 1):
            pane = host.getTabWidget("pane%d" % i)
            if pane is not None:
                _kept.append(pane)
                found.append(pane)
        return found

    def find_tab(host, label):
        """The (pane, index) of the tab labelled label, (None, -1) when no pane holds it."""
        for pane in panes(host):
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    return pane, t
        return None, -1

    def current_of(pane):
        w = pane.currentWidget()
        if w is not None:
            _kept.append(w)
        return w

    def placed_viewer_tabs(host):
        """The labels of the viewer tabs some pane lists. A tab taken out of its pane keeps the
        pane as its Qt parent, so only the panes' own tab lists say what is placed."""
        labels = set(["Viewer1"])
        for b in host.getChildren():
            if b.getPluginID() == sg.BUILDER:
                v = graph_viewer(b)
                if v is not None:
                    labels.add(tab_label(b, v))
        return set(pane.getTabLabel(t) for pane in panes(host) for t in range(pane.count())) & labels

    def graph_viewer(builder):
        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        return viewers[0] if viewers else None

    def tab_label(builder, viewer):
        return "%s/%s" % (builder.getLabel(), viewer.getLabel())

    def graph_tab(host, builder):
        for name in (builder.getLabel(), builder.getScriptName()):
            pane, index = find_tab(host, name)
            if pane is not None:
                return pane, index
        return None, -1

    def gl_of(tab):
        found = [w for w in tab.findChildren(QWidget) if gt.class_name(w) == "ViewerGL"]
        return found[0] if found else None

    def picture(tab):
        """The colours of a grid of screen pixels over the viewer: a screen grab, as a widget grab
        of the GL viewer can come out blank under llvmpipe."""
        gl = gl_of(tab)
        if gl is None or not gl.isVisible():
            return None
        QApplication.processEvents()
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        rect = gl.rect()
        colours = []
        for j in range(GRID):
            for i in range(GRID):
                x = rect.left() + rect.width() * (i + 1) // (GRID + 1)
                y = rect.top() + rect.height() * (j + 1) // (GRID + 1)
                p = gl.mapToGlobal(rect.topLeft())
                c = QColor(image.pixel(p.x() + x, p.y() + y))
                colours.append((c.red(), c.green(), c.blue()))
        return tuple(colours)

    def patterned(tab):
        colours = picture(tab)
        return colours is not None and len(set(colours)) > 1

    def press_one(graph, node):
        """Selects node alone and presses 1 over its graph."""
        app.selectNode(node, True)
        yield from sg.focus_graph(graph)
        sg.key_click(graph, Qt.Key_1, Qt.NoModifier)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

    def open_and_check(host, builder, viewer_pane, before):
        """Opens builder's graph and checks its Viewer's tab is current beside before in
        viewer_pane. A generator for gt.run(); returns the viewer tab widget."""
        viewer = graph_viewer(builder)
        label = tab_label(builder, viewer)
        before_index = viewer_pane.getCurrentIndex()
        graph = yield from pg.show_builder(host, builder)
        ok = yield ("until", lambda: find_tab(host, label)[0] is not None, POLL_TIMEOUT_S)
        require(ok, "opening the builder's graph places its Viewer's tab")
        pane, index = find_tab(host, label)
        # getTabWidget wraps the pane in a new object on every call, so panes compare by name.
        check(pane.getScriptName() == viewer_pane.getScriptName(), "the Viewer's tab joins the main viewer's pane")
        check(before_index < 0 or index == before_index + 1,
              "the Viewer's tab sits beside the tab that was current (%d after %d)" % (index, before_index))
        check(pane.getCurrentIndex() == index, "the Viewer's tab is current")
        tab = current_of(pane)
        require(tab is not None and gt.class_name(tab) == "ViewerTab", "the current tab is a viewer tab")
        check(before is None or address(tab) != address(before), "the main viewer's tab is no longer current")
        return graph, tab

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        main_viewer = app.getNode("Viewer1")
        viewer_pane, main_index = find_tab(app, "Viewer1")
        require(viewer_pane is not None, "a pane holds Viewer1's tab")
        viewer_pane.setCurrentIndex(main_index)
        QApplication.processEvents()
        main_tab = current_of(viewer_pane)
        require(main_tab is not None, "Viewer1's tab is current")

        gt.section("make builders")
        placed_before = placed_viewer_tabs(app)
        tabs_before = sum(p.count() for p in panes(app))
        builders = []
        for i in range(BUILDERS):
            builders.append(sg.create(app, sg.BUILDER, 300 * i, 0))
        yield ("sleep", SETTLE_MS)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check(all(graph_viewer(b) is not None for b in builders), "every builder holds its own Viewer")
        check(placed_viewer_tabs(app) == placed_before, "making %d builders places no viewer tab" % BUILDERS)
        tabs_after = sum(p.count() for p in panes(app))
        check(tabs_after == tabs_before, "making %d builders opens no tab (%d, then %d)" % (BUILDERS, tabs_before, tabs_after))
        check(address(current_of(viewer_pane)) == address(main_tab), "Viewer1's tab stays current")

        gt.section("open the graph")
        builder = builders[0]
        builder_name = builder.getScriptName()
        viewer = graph_viewer(builder)
        checker = sg.create(app, CHECKER, 0, 0, builder)
        other = sg.create(app, CHECKER, 0, 300, builder)
        require(sg.view(viewer, checker), "the builder's Viewer shows the checkerboard")
        graph, tab = yield from open_and_check(app, builder, viewer_pane, main_tab)
        ok = yield ("until", lambda: patterned(tab), RENDER_TIMEOUT_S)
        check(ok, "the builder's viewer draws the checkerboard")
        check(placed_viewer_tabs(app) - placed_before == set([tab_label(builder, viewer)]),
              "only the opened builder's viewer tab is placed")
        gt.shot("shader_view_tab_open.png")

        gt.section("number keys")
        main_input = main_viewer.getInput(0)
        main_input_name = main_input.getScriptName() if main_input is not None else None
        yield from press_one(graph, other)
        inner = viewer.getInput(0)
        check(inner is not None and inner.getScriptName() == other.getScriptName(),
              "pressing 1 in the builder's graph connects the builder's Viewer")
        now = main_viewer.getInput(0)
        check((now.getScriptName() if now is not None else None) == main_input_name,
              "pressing 1 in the builder's graph leaves Viewer1 alone")
        require(sg.view(viewer, checker), "the builder's Viewer shows the checkerboard again")

        gt.section("close the graph")
        pane, index = graph_tab(app, builder)
        require(pane is not None, "a pane holds the builder's graph tab")
        pane.closeTab(index)
        QApplication.processEvents()
        label = tab_label(builder, viewer)
        ok = yield ("until", lambda: find_tab(app, label)[0] is None, POLL_TIMEOUT_S)
        check(ok, "closing the graph takes its Viewer's tab out of every pane")
        check(not tab.isVisible(), "the Viewer's tab widget is hidden")
        gl = gl_of(tab)
        check(gl is not None and not gl.isVisible(), "the hidden viewer is not drawn, so nothing renders for it")
        check(address(current_of(viewer_pane)) == address(main_tab), "Viewer1's tab is current again")
        check(placed_viewer_tabs(app) == placed_before, "no builder's viewer tab is placed")

        gt.section("reopen the graph")
        graph, tab = yield from open_and_check(app, builder, viewer_pane, main_tab)
        ok = yield ("until", lambda: patterned(tab), RENDER_TIMEOUT_S)
        check(ok, "the reopened viewer draws the checkerboard")

        gt.section("save and reload")
        viewer_name = viewer.getScriptName()
        path = os.path.join(gt.OUT, "shader_view_tab.ntpz")
        host, builder = yield from pg.save_and_reload(app, path, builder_name)
        ok = yield ("until", lambda: gt.viewer_up(), STARTUP_TIMEOUT_S)
        require(ok, "a viewer is up after loading")
        viewer = builder.getNode(viewer_name)
        require(viewer is not None, "the builder's Viewer is back")
        label = tab_label(builder, viewer)
        graph_pane, _ = graph_tab(host, builder)
        viewer_tab_pane, _ = find_tab(host, label)
        check((graph_pane is None) == (viewer_tab_pane is None),
              "after loading, the Viewer's tab is placed exactly when its graph is (graph %s, viewer %s)"
              % (graph_pane is not None, viewer_tab_pane is not None))
        expected = 1 + (1 if viewer_tab_pane is not None else 0)
        placed = placed_viewer_tabs(host)
        check(len(placed) == expected, "after loading, only Viewer1's tab and the open graph's are placed (%r)" % sorted(placed))
        viewer_pane, main_index = find_tab(host, "Viewer1")
        require(viewer_pane is not None, "a pane holds Viewer1's tab after loading")
        if viewer_tab_pane is None:
            viewer_pane.setCurrentIndex(main_index)
            QApplication.processEvents()
            main_tab = current_of(viewer_pane)
            graph, tab = yield from open_and_check(host, builder, viewer_pane, main_tab)
        else:
            tab = current_of(viewer_tab_pane)
        ok = yield ("until", lambda: patterned(tab), RENDER_TIMEOUT_S)
        check(ok, "the restored viewer draws the checkerboard")
        gt.shot("shader_view_tab_reloaded.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
