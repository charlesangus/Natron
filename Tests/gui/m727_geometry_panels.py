"""Screenshots of every F21 geometry node's properties panel as it sits in the Properties bin.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/m727_geometry_panels.py

Each node gets a GeoPrimitive on its first input (when it has one) so the panel is not in an error
state. Shots land in $NATRON_GUI_TEST_OUT:
  - m727-<Node>.png: the panel scrolled to the top;
  - m727-<Node>-2.png: the panel scrolled to the bottom, only when its content is taller than the bin;
  - for multi-page nodes (GeoBoolean, GeoPolyExtrude), the same pair per page tab, named
    m727-<Node>-<Page>.png and m727-<Node>-<Page>-2.png.

Asserts, per node: it was created, its panel opened, and the screenshot was saved.
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
WATCHDOG_S = 900
SETTLE_MS = 600

NODES = [
    "GeoAttribCreate", "GeoConvert", "GeoCurve", "GeoNormals", "GeoPeak", "GeoClean", "GeoSmooth",
    "GeoAttribBlur", "GeoAttribPromote", "GeoAttribRandomize", "GeoCarve", "GeoConnectivity",
    "GeoDivide", "GeoMeasure", "GeoRevolve", "GeoSort", "GeoTriangulate", "GeoAttribNoise",
    "GeoAttribTransfer", "GeoBend", "GeoBoolean", "GeoCopyToPoints", "GeoFuse", "GeoGroup",
    "GeoLattice", "GeoMountain", "GeoPointDeform", "GeoPolyBevel", "GeoPolyExtrude",
    "GeoPolyReduce", "GeoRay", "GeoRemesh", "GeoResample", "GeoSweep", "GeoTrail",
]
MULTI_PAGE = ("GeoBoolean", "GeoPolyExtrude")
# Tabs every panel has; they are not node pages.
HOST_TABS = ("Node", "Info")

try:
    import NatronEngine
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QScrollArea, QTabWidget

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        if views:
            _held.append(views[0])
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        _held.append(panel)
                        return panel
                except RuntimeError:
                    continue
        return None

    def visible_scroll_areas(panel):
        areas = [a for a in panel.findChildren(QScrollArea) if a.isVisible() and a.widget() is not None]
        _held.extend(areas)
        return areas

    def overflowing_areas(panel):
        return [a for a in visible_scroll_areas(panel) if a.widget().height() > a.viewport().height() + 2]

    def scroll_all(panel, to_bottom):
        for area in visible_scroll_areas(panel):
            bar = area.verticalScrollBar()
            bar.setValue(bar.maximum() if to_bottom else bar.minimum())
        QApplication.processEvents()

    def page_tabs(panel):
        tab_widgets = [t for t in panel.findChildren(QTabWidget) if t.isVisible()]
        _held.extend(tab_widgets)
        if not tab_widgets:
            return None
        return max(tab_widgets, key=lambda t: t.count())

    def file_part(text):
        return re.sub(r"[^A-Za-z0-9]+", "", text)

    def save_panel(stem, panel):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size())
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, stem + ".png")
        saved = screen.copy(rect).save(path) and os.path.isfile(path)
        if saved:
            report("SHOT " + path)
        check(saved, "saved " + stem + ".png")

    def shoot(stem, panel):
        scroll_all(panel, False)
        save_panel(stem, panel)
        if overflowing_areas(panel):
            scroll_all(panel, True)
            save_panel(stem + "-2", panel)
            scroll_all(panel, False)

    def steps():
        gt.section("geometry panels")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}

        source = app.createNode("GeoPrimitive", -1, None, props)
        require(source is not None, "create GeoPrimitive", gt.plugin_problem("GeoPrimitive"))
        source.setPosition(0, -200)

        for name in NODES:
            gt.close_all_panels()
            node = app.createNode(name, -1, None, props)
            check(node is not None, "create " + name)
            if node is None:
                continue
            node.setPosition(0, 0)
            if node.getMaxInputCount() > 0:
                check(node.connectInput(0, source), "connect GeoPrimitive to " + name)
            app.selectNode(node, True)
            QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
            ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
            check(ok, "open %s's settings panel" % name)
            if ok:
                yield ("sleep", SETTLE_MS)
                panel = panel_of(node)
                tabs = page_tabs(panel) if name in MULTI_PAGE else None
                if tabs is None:
                    shoot("m727-" + name, panel)
                else:
                    for i in range(tabs.count()):
                        label = tabs.tabText(i).replace("&", "")
                        if label in HOST_TABS:
                            continue
                        tabs.tabBar().setCurrentIndex(i)
                        yield ("sleep", SETTLE_MS)
                        shoot("m727-%s-%s" % (name, file_part(label)), panel)
            gt.close_all_panels()
            node.destroy()
            yield ("sleep", 200)

    gt.run(steps())
except Exception:
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + traceback.format_exc() + "\n")
    os._exit(1)
