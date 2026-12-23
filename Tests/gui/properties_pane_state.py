"""Checks that double-clicking a node shows its panel even when the Properties pane cannot be seen.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/properties_pane_state.py

For each state of the Properties pane, a double-click on a Blur node in the node graph must:
  - shown: open the panel in the pane, with the Properties tab current;
  - hidden tab (another tab in front of it in the same pane): bring the Properties tab to the front;
  - not in the layout (the Properties tab closed): open the panel in a floating window, leave the
    Properties tab closed, and bring a minimised floating window back, shown and active, on a second
    double-click; with the open-panel limit reached by docked panels, a never-opened node's panel
    floats and closes no other panel.
The state of the pane is read from the tab widget (current tab label, tab count) and the panel's
ancestors, as the C++ state is not scriptable. Shots: shown.png, hidden-tab.png, not-in-layout.png.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 400
WATCHDOG_S = 200

BLUR_ID = "Blur"
PROPERTIES_LABEL = "Properties"
GRAPH_LABEL = "Node Graph"
PROPERTIES_TAB = "properties"
OTHER_TAB = "curveEditor"
MAX_PANELS_PARAM = "maxPanels"

try:
    import faulthandler

    import NatronGui
    from PySide6.QtCore import QPoint, QPointF, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report, require

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def root_graph():
        graphs = [w for w in gt.widgets_of("NodeGraph") if w.isVisible()]
        return graphs[0] if graphs else None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if gt.class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def properties_pane_name():
        """Script name of the pane holding the Properties tab, or None when it is in no pane."""
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == PROPERTIES_LABEL and gt.class_name(w) == "QScrollArea":
                    pane = ancestor_of_class(w, "TabWidget")
                    return pane.objectName() if pane is not None else None
            except RuntimeError:
                continue
        return None

    def tab_labels(pane):
        return [pane.getTabLabel(i) for i in range(pane.count())]

    def properties_current(pane_name):
        pane = app.getTabWidget(pane_name)
        labels = tab_labels(pane)
        return PROPERTIES_LABEL in labels and labels[pane.getCurrentIndex()] == PROPERTIES_LABEL

    def blur_panel():
        for w in gt.widgets_of("NodeSettingsPanel"):
            try:
                if w.isVisible():
                    return w
            except RuntimeError:
                continue
        return None

    def open_panel_count():
        count = 0
        for w in gt.widgets_of("NodeSettingsPanel"):
            try:
                if not w.isHidden():
                    count += 1
            except RuntimeError:
                continue
        return count

    def floating_blur_panel():
        panel = blur_panel()
        if panel is None:
            return None
        window = ancestor_of_class(panel, "FloatingWidget")
        return window if window is not None and window.isVisible() else None

    def activate_main():
        win = main_window()
        win.activateWindow()
        win.raise_()
        ok = yield ("until", lambda: main_window() is not None and main_window().isActiveWindow(), 10.0)
        require(ok, "the main window is active")

    def double_click(node, recenter=True):
        graph = root_graph()
        require(graph is not None, "a visible node graph to double-click in")
        x, y = node.getPosition()
        w, h = node.getSize()
        if recenter:
            graph.resetTransform()
            graph.centerOn(x + w / 2.0, y + h / 2.0)
        QApplication.processEvents()
        pos = graph.mapFromScene(QPointF(x + w / 2.0, y + h / 2.0))
        QTest.mouseDClick(graph.viewport(), Qt.LeftButton, Qt.NoModifier, pos)
        QApplication.processEvents()
        return graph.viewport().mapToGlobal(pos)

    NODE_MARGIN = 8

    def screen_rect(point):
        screen = QGuiApplication.screenAt(point) or QGuiApplication.primaryScreen()
        return screen.availableGeometry()

    def node_extent(node):
        graph = root_graph()
        viewport = graph.viewport()
        x, y = node.getPosition()
        w, h = node.getSize()
        mid = x + w / 2.0
        half = w / 2.0
        left = viewport.mapToGlobal(graph.mapFromScene(QPointF(mid - half, y))).x()
        right = viewport.mapToGlobal(graph.mapFromScene(QPointF(mid + half, y))).x()
        return left, right

    def check_placed_beside(window, node, click, label, expect_left=None):
        frame = window.frameGeometry()
        avail = screen_rect(click)
        node_left, node_right = node_extent(node)
        fits_right = node_right + NODE_MARGIN + frame.width() <= avail.right() + 1
        placed_left = frame.right() < node_left
        if fits_right:
            right_gap = frame.left() - node_right
            check(abs(right_gap - NODE_MARGIN) <= 2 or frame.left() == avail.left(),
                  label + ": the window's left edge is clear of the node's right edge by the margin"
                  " (frame left %d, node right %d, gap %d, expected %d)"
                  % (frame.left(), node_right, right_gap, NODE_MARGIN))
        else:
            left_gap = node_left - (frame.left() + frame.width())
            check(placed_left, label + ": the window sits left of the node near the right screen edge"
                  " (frame %d..%d, node left %d)" % (frame.left(), frame.right(), node_left))
            check(abs(left_gap - NODE_MARGIN) <= 2 or frame.right() == avail.right(),
                  label + ": the window's right edge is clear of the node's left edge by the margin"
                  " (frame right %d, node left %d, gap %d, expected %d)"
                  % (frame.left() + frame.width(), node_left, left_gap, NODE_MARGIN))
        if expect_left is not None:
            check(placed_left == expect_left, label + ": the window is on the expected side"
                  " (placed left %s, expected left %s)" % (placed_left, expect_left))
        check(not frame.contains(click), label + ": the window does not cover the double-click point")
        check(avail.contains(frame), label + ": the window is within the screen"
              " (frame %d,%d %dx%d)" % (frame.left(), frame.top(), frame.width(), frame.height()))
        check(abs(frame.top() - click.y()) <= 2 or frame.top() == avail.top() or frame.bottom() == avail.bottom(),
              label + ": the window is aligned vertically with the click or clamped to the screen"
              " (frame top %d, click y %d)" % (frame.top(), click.y()))

    def show_graph():
        for name in [w.objectName() for w in gt.widgets_of("TabWidget")]:
            pane = app.getTabWidget(name)
            if pane is not None and GRAPH_LABEL in tab_labels(pane):
                pane.setCurrentIndex(tab_labels(pane).index(GRAPH_LABEL))
        ok = yield ("until", lambda: root_graph() is not None, POLL_TIMEOUT_S)
        require(ok, "the node graph is visible")

    def reset_panels():
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

    def steps():
        ok = yield ("until", lambda: root_graph() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        pane_name = properties_pane_name()
        require(pane_name is not None, "the Properties tab is in a pane in the default layout")
        other_home = None

        node = app.createNode(BLUR_ID)
        require(node is not None, "create Blur", gt.plugin_problem(BLUR_ID))
        node.setPosition(200, 200)
        yield from reset_panels()
        yield from activate_main()

        gt.section("shown")
        check(properties_current(pane_name), "the Properties tab starts current in %s" % pane_name)
        double_click(node)
        ok = yield ("until", lambda: blur_panel() is not None, POLL_TIMEOUT_S)
        check(ok, "shown: double-click opens Blur's panel")
        check(properties_current(pane_name), "shown: the Properties tab stays current")
        check(floating_blur_panel() is None, "shown: the panel is docked, not floating")
        gt.shot("shown.png")

        gt.section("hidden tab")
        yield from reset_panels()
        for candidate in [w.objectName() for w in gt.widgets_of("TabWidget")]:
            pane = app.getTabWidget(candidate)
            if pane is not None and "Curve Editor" in tab_labels(pane):
                other_home = candidate
        require(app.moveTab(OTHER_TAB, app.getTabWidget(pane_name)), "move the curve editor into the Properties pane")
        pane = app.getTabWidget(pane_name)
        pane.setCurrentIndex(pane.count() - 1)
        yield ("sleep", SETTLE_MS)
        check(not properties_current(pane_name), "hidden tab: the Properties tab is behind another tab")
        yield from activate_main()
        double_click(node)
        ok = yield ("until", lambda: properties_current(pane_name), POLL_TIMEOUT_S)
        check(ok, "hidden tab: double-click brings the Properties tab to the front")
        check(blur_panel() is not None, "hidden tab: Blur's panel is open")
        gt.shot("hidden-tab.png")
        if other_home is not None:
            app.moveTab(OTHER_TAB, app.getTabWidget(other_home))
        yield ("sleep", SETTLE_MS)
        yield from show_graph()

        gt.section("not in the layout")
        yield from reset_panels()
        pane = app.getTabWidget(pane_name)
        pane.closeTab(tab_labels(pane).index(PROPERTIES_LABEL))
        pane = None
        yield ("sleep", SETTLE_MS)
        check(properties_pane_name() is None, "not in layout: the Properties tab is in no pane")
        yield from show_graph()
        yield from activate_main()
        click = double_click(node)
        ok = yield ("until", lambda: floating_blur_panel() is not None, POLL_TIMEOUT_S)
        check(ok, "not in layout: double-click floats Blur's panel")
        check(properties_pane_name() is None, "not in layout: the Properties tab is not re-created")
        first = floating_blur_panel()
        yield ("sleep", SETTLE_MS)
        check_placed_beside(first, node, click, "not in layout")
        gt.shot("not-in-layout.png")
        first.showMinimized()
        ok = yield ("until", lambda: first.isMinimized(), POLL_TIMEOUT_S)
        require(ok, "not in layout: the floating window can be minimised")
        yield from activate_main()
        check(first.isMinimized(), "not in layout: the minimised window stays minimised until double-clicked")
        double_click(node, recenter=False)
        ok = yield ("until", lambda: not first.isMinimized() and first.isVisible(), POLL_TIMEOUT_S)
        check(ok, "not in layout: a second double-click restores the minimised floating window")
        ok = yield ("until", lambda: first.isActiveWindow(), POLL_TIMEOUT_S)
        check(ok, "not in layout: a second double-click activates the floating window")
        second = floating_blur_panel()
        check(second is not None, "not in layout: a second double-click keeps the panel floating")
        check(second is not None and second == first,
              "not in layout: the second double-click reuses the same floating window")
        if second is not None:
            check_placed_beside(second, node, click, "not in layout, restored")
        first = second = None

        gt.section("not in the layout, node near the right screen edge")
        yield from reset_panels()
        yield from show_graph()
        yield from activate_main()
        main = main_window()
        original_pos = main.pos()
        graph = root_graph()
        viewport = graph.viewport()
        right_x = viewport.mapToGlobal(QPoint(viewport.width() - 20, 0)).x()
        target_x = screen_rect(viewport.mapToGlobal(QPoint(0, 0))).right() - 30
        main.move(original_pos.x() + target_x - right_x, original_pos.y())
        graph = viewport = None
        ok = yield ("until", lambda: abs(main.pos().x() - original_pos.x() - (target_x - right_x)) <= 2, POLL_TIMEOUT_S)
        check(ok, "right edge: the main window moved so the graph reaches the screen's right edge")
        yield ("sleep", SETTLE_MS)
        yield from activate_main()
        edge_node = app.createNode(BLUR_ID)
        graph = root_graph()
        viewport = graph.viewport()
        edge_scene = graph.mapToScene(QPoint(viewport.width() - 20, viewport.height() // 2))
        edge_node.setPosition(edge_scene.x() - 40, edge_scene.y() - 20)
        graph = viewport = None
        yield ("sleep", SETTLE_MS)
        edge_click = double_click(edge_node, recenter=False)
        ok = yield ("until", lambda: floating_blur_panel() is not None, POLL_TIMEOUT_S)
        check(ok, "right edge: double-click floats Blur's panel")
        edge_window = floating_blur_panel()
        yield ("sleep", SETTLE_MS)
        if edge_window is not None:
            check_placed_beside(edge_window, edge_node, edge_click, "right edge", expect_left=True)
            edge_avail = screen_rect(edge_click)
            edge_right = node_extent(edge_node)[1]
            check(edge_right + NODE_MARGIN + edge_window.frameGeometry().width() > edge_avail.right() + 1,
                  "right edge: the node is close enough to the screen edge that the window cannot fit on the right"
                  " (node right %d, window width %d, screen right %d)"
                  % (edge_right, edge_window.frameGeometry().width(), edge_avail.right()))
        edge_window = edge_node = None
        main.move(original_pos)
        ok = yield ("until", lambda: main.pos() == original_pos, POLL_TIMEOUT_S)
        check(ok, "right edge: the main window is moved back")
        main = None

        yield from reset_panels()
        app.moveTab(PROPERTIES_TAB, app.getTabWidget(pane_name))
        yield ("sleep", SETTLE_MS)

        gt.section("not in the layout, panel limit reached")
        limit_param = NatronGui.natron.getSettings().getParam(MAX_PANELS_PARAM)
        previous_limit = limit_param.get()
        limit_param.set(2)
        limit_param = None
        docked = [app.createNode(BLUR_ID), app.createNode(BLUR_ID)]
        fresh = app.createNode(BLUR_ID)
        for i, n in enumerate(docked + [fresh]):
            n.setPosition(200 + 250 * (i + 1), 200)
        yield from reset_panels()
        yield from activate_main()
        for n in docked:
            double_click(n)
            yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: open_panel_count() == 2, POLL_TIMEOUT_S)
        check(ok, "limit: two docked panels are open")
        pane = app.getTabWidget(pane_name)
        pane.closeTab(tab_labels(pane).index(PROPERTIES_LABEL))
        pane = None
        yield ("sleep", SETTLE_MS)
        check(properties_pane_name() is None, "limit: the Properties tab is in no pane")
        yield from show_graph()
        yield from activate_main()
        double_click(fresh)
        ok = yield ("until", lambda: floating_blur_panel() is not None, POLL_TIMEOUT_S)
        check(ok, "limit: double-click floats the panel of a never-opened node")
        check(open_panel_count() == 3, "limit: no other open panel was closed")
        check(properties_pane_name() is None, "limit: the Properties tab is not re-created")
        docked = fresh = None

        yield from reset_panels()
        NatronGui.natron.getSettings().getParam(MAX_PANELS_PARAM).set(previous_limit)
        app.moveTab(PROPERTIES_TAB, app.getTabWidget(pane_name))
        yield ("sleep", SETTLE_MS)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
