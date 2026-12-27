"""GeoAttribDelete is listed with its icon in the Geometry > Modify toolbar submenu, and its properties
panel carries the documented knobs in order with their labels and defaults.

Checks:
  - the Modify submenu lists GeoAttribDelete with a non-null icon;
  - the node's knobs are, in order, Prepend Reference and Delete Non Selected (both off) and the four
    attribute-class patterns (all empty), each with its documented label;
  - the node's settings panel opens and shows those labels.

Screenshots go to $NATRON_GUI_TEST_OUT: m874_modify_menu.png (Modify submenu open) and
m874_panel.png (the properties panel).

Usage: Tests/gui/run-gui-test.sh Tests/gui/m874_geo_attrib_delete.py [natron-binary]
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 20.0
SETTLE_MS = 500
WATCHDOG_S = 150

PLUGIN = "GeoAttribDelete"
PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"

KNOBS = [
    ("prependReference", "Prepend Reference", False),
    ("deleteNonSelected", "Delete Non Selected", False),
    ("pointAttributes", "Point Attributes", ""),
    ("vertexAttributes", "Vertex Attributes", ""),
    ("primitiveAttributes", "Primitive Attributes", ""),
    ("detailAttributes", "Detail Attributes", ""),
]

try:
    import NatronGui
    from PySide6.QtCore import QMetaObject, QPoint
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def owned_submenu(menu, grouping):
        for a in menu.actions():
            if a.property(PROP_OWNED) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                return a, gt.menu_of(a)
        return None, None

    def panel_of(node):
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

    def visible_labels(panel):
        found = []
        for w in panel.findChildren(QLabel):
            try:
                if w.isVisible():
                    found.append(w.text())
            except RuntimeError:
                continue
        return found

    def steps():
        ok = yield ("until", lambda: len([w for w in gt.widgets_of("Gui") if w.isVisible()]) > 0, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gui = hold([w for w in gt.widgets_of("Gui") if w.isVisible()][0])
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("toolbar menu")
        require(PLUGIN in set(NatronGui.natron.getPluginIDs()), PLUGIN + " is registered", gt.plugin_problem(PLUGIN))
        menu = NatronGui.natron.nodesMenu()
        require(menu is not None, "natron.nodesMenu() returns a menu")
        _, geo_menu = owned_submenu(menu, "Geometry")
        require(geo_menu is not None, "the nodes menu has a Geometry submenu")
        _, modify_menu = owned_submenu(geo_menu, "Modify")
        require(modify_menu is not None, "the Geometry menu has a Modify submenu")
        leaves = [a for a in modify_menu.actions() if a.property(PROP_OWNED) and a.property(PROP_ID) == PLUGIN]
        check(len(leaves) == 1, "the Modify submenu lists %s exactly once (got %d)" % (PLUGIN, len(leaves)))
        if leaves:
            check(PLUGIN in leaves[0].text(), "its menu entry is labelled %s (got %r)" % (PLUGIN, leaves[0].text()))
            check(not leaves[0].icon().isNull(), "its menu entry has an icon")

        def open_popups():
            return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

        # Hover-opening a submenu is unreliable under Xvfb, so the Modify popup is placed beside the
        # Geometry popup directly.
        anchor = gui.mapToGlobal(gui.rect().topLeft())
        geo_menu.popup(anchor)
        QApplication.processEvents()
        modify_menu.popup(QPoint(anchor.x() + geo_menu.sizeHint().width(), anchor.y()))
        yield ("sleep", SETTLE_MS)
        check(modify_menu.isVisible(), "the Modify submenu is open")
        gt.shot("m874_modify_menu.png")
        for p in open_popups():
            p.close()
        yield ("sleep", SETTLE_MS)

        gt.section("panel")
        node = app.createNode(PLUGIN)
        require(node is not None, "create " + PLUGIN, gt.plugin_problem(PLUGIN))
        params = [node.getParam(name) for name, _, _ in KNOBS]
        for (name, label, default), param in zip(KNOBS, params):
            if param is None:
                check(False, "%s has a %s parameter" % (PLUGIN, name))
                continue
            check(param.getLabel() == label, "%s is labelled %r (got %r)" % (name, label, param.getLabel()))
            check(param.getValue() == default, "%s defaults to %r (got %r)" % (name, default, param.getValue()))
        script_order = [str(p.getScriptName()) for p in node.getParams() if p.getScriptName() in dict((n, 1) for n, _, _ in KNOBS)]
        check(script_order == [n for n, _, _ in KNOBS], "the knobs appear in order %r (got %r)" % ([n for n, _, _ in KNOBS], script_order))

        opened = False
        for attempt in range(2):
            gt.close_all_panels()
            yield ("sleep", 300)
            app.clearSelection()
            for p in open_popups():
                p.hide()
            gui.activateWindow()
            gui.raise_()
            app.selectNode(node, True)
            QApplication.processEvents()
            views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
            if views:
                QMetaObject.invokeMethod(hold(views[0]), "showSelectedNodeSettingsPanel")
            opened = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
            if opened:
                break
            report("NOTE the settings panel did not open (attempt %d)" % (attempt + 1))
        check(opened, "the settings panel opens")
        if opened:
            yield ("sleep", SETTLE_MS)
            shown = visible_labels(panel_of(node))
            for _, label, _ in KNOBS:
                check(any(label in t for t in shown), "the panel shows the %r label" % label)
            gt.shot("m874_panel.png")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
