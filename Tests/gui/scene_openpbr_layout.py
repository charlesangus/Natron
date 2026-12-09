"""The USDOpenPBR properties panel fits a 1920x1080 screen on every tab: the panel lies within the
screen and none of the tab's widgets reaches past the panel's right edge. A screenshot of the
panel on each tab goes to $NATRON_GUI_TEST_OUT/shots/, one file per tab.

Usage: Tests/gui/run-gui-test.sh Tests/gui/scene_openpbr_layout.py
"""
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SCREEN_W = 1920
SCREEN_H = 1080
TABS = ["Base", "Specular", "Transmission", "Subsurface", "Fuzz", "Coat", "Thin Film", "Emission", "Geometry"]

try:
    from PySide6.QtCore import QMetaObject, QRect
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTabWidget, QWidget

    import guitest as gt
    from guitest import check, report, require

    SHOT_DIR = os.path.join(gt.OUT, "shots")
    os.makedirs(SHOT_DIR, exist_ok=True)

    def node_graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        return views[0] if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in gt.widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return panel
                except RuntimeError:
                    continue
        return None

    def material_tabs(panel):
        """The panel's tab widget holding the material's layers, not the Controls/Node/Info pages."""
        for tabs in panel.findChildren(QTabWidget):
            names = [tabs.tabText(i) for i in range(tabs.count())]
            if all(t in names for t in TABS):
                return tabs
        return None

    def screen_rect():
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        return QRect(0, 0, screen.width(), screen.height())

    def global_rect(w):
        return QRect(w.mapToGlobal(w.rect().topLeft()), w.size())

    def shot_of(panel, name):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = global_rect(panel).intersected(screen_rect())
        path = os.path.join(SHOT_DIR, name + ".png")
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def overhang(panel, page):
        """The widgets of page that are shown and reach past the panel's right edge."""
        limit = global_rect(panel).right()
        wide = []
        for w in page.findChildren(QWidget):
            try:
                if w.isVisible() and w.width() > 0 and global_rect(w).right() > limit:
                    wide.append(gt.class_name(w))
            except RuntimeError:
                continue
        return wide

    def steps():
        gt.section("OpenPBR panel layout")
        ok = yield ("until", lambda: node_graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is on screen")
        view = node_graph_view()
        screen = screen_rect()
        check(screen.width() == SCREEN_W and screen.height() == SCREEN_H,
              "the screen is %dx%d (is %dx%d)" % (SCREEN_W, SCREEN_H, screen.width(), screen.height()))
        gt.close_all_panels()
        node = app.createNode("USDOpenPBR")
        require(node is not None, "create USDOpenPBR", gt.plugin_problem("USDOpenPBR"))
        node.setPosition(0, 0)
        app.selectNode(node, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        require(ok, "open the settings panel")
        yield ("sleep", 600)
        panel = panel_of(node)
        ok = yield ("until", lambda: material_tabs(panel) is not None, POLL_TIMEOUT_S)
        require(ok, "the panel has a tab for each of %s" % ", ".join(TABS))
        tabs = material_tabs(panel)
        check(global_rect(panel).intersected(screen) == global_rect(panel), "the panel lies within the screen")
        for index in range(tabs.count()):
            name = tabs.tabText(index)
            if name not in TABS:
                continue
            tabs.setCurrentIndex(index)
            yield ("sleep", 400)
            check(tabs.currentIndex() == index, "select the %s tab" % name)
            page = tabs.currentWidget()
            wide = overhang(panel, page)
            check(not wide, "%s: no widget reaches past the panel's right edge (%r)" % (name, wide))
            check(global_rect(panel).intersected(screen) == global_rect(panel),
                  "%s: the panel still lies within the screen" % name)
            shot_of(panel, "openpbr_" + name.replace(" ", "_").lower())
        node.destroy()

    gt.run(steps())
except Exception:
    import traceback
    report_line = traceback.format_exc()
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + report_line + "\n")
    os._exit(1)
