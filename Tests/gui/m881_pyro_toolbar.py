"""Pyro is a top-level node toolbar group beside Particles, with its own icon, in both the Universal
and Geometry toolbar modes. Its menu lists the pyro nodes, microsolvers and toolsets directly, and no VDB/Pyro submenu exists
under VDB. Screenshots of the toolbar in each mode and of the open Pyro menu go to
$NATRON_GUI_TEST_OUT/m881-*.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m881_pyro_toolbar.py [natron-binary]
"""
import os
import re
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 150

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
MODE_BUTTON = "toolbarModeButton"
ICON_SIZE = 24
PYRO_NODES = [
    "PyroSolver", "PyroSource", "VolumeRasterizeAttributes", "PyroBuoyancy", "PyroDiffuse",
    "PyroDissipate", "PyroDisturb", "PyroFieldForce", "PyroFieldWrangle", "PyroMerge", "PyroSharpen", "PyroShred", "PyroSpeedLimit",
    "PyroTurbulence", "PyroVortexConfine", "PyroWind",
]
PYRO_TOOLSETS = [
    "PyroSmokeToolset", "PyroFireToolset", "PyroExplosionToolset", "PyroColorSmokeToolset", "PyroCollisionToolset",
    "PyroCacheToolset",
]

try:
    import NatronGui
    import shiboken6
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QMenu, QToolBar

    import guitest as gt
    from guitest import check, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def ptr(obj):
        return shiboken6.getCppPointer(obj)[0]

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def toolbox_widgets(gui):
        bars = gui.findChildren(QToolBar)
        _held.extend(bars)
        widgets = []
        for bar in bars[:1]:
            for a in bar.actions():
                w = bar.widgetForAction(a)
                if w is not None:
                    widgets.append(w)
        _held.extend(widgets)
        return widgets

    def mode_button_up(gui):
        return any(w.objectName() == MODE_BUTTON for w in toolbox_widgets(gui))

    def node_buttons(gui):
        return [w for w in toolbox_widgets(gui)
                if w.objectName() != MODE_BUTTON and hasattr(w, "menu") and gt.menu_of(w) is not None]

    def top_level(grouping):
        for a in NatronGui.natron.nodesMenu().actions():
            if owned(a) and gt.menu_of(a) is not None and a.property(PROP_GROUPING) == grouping:
                return a, gt.menu_of(a)
        return None, None

    def icon_bytes(icon):
        return icon.pixmap(ICON_SIZE, ICON_SIZE).toImage().constBits().tobytes()

    def open_popups():
        return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

    def shoot_menu(button, name):
        def grab_popup():
            if open_popups():
                gt.shot(name)
            for p in open_popups():
                p.close()

        QTimer.singleShot(SETTLE_MS, grab_popup)
        QTimer.singleShot(SETTLE_MS + 3000, lambda: [p.close() for p in open_popups()])
        button.showMenu()
        QApplication.processEvents()

    def plain_label(b):
        return re.sub(r"<[^>]*>", "", b.toolTip() or "").strip()

    def check_mode(area, gui):
        buttons = node_buttons(gui)
        pyro = [b for b in buttons if plain_label(b) == "Pyro"]
        if not check(len(pyro) == 1, "%s: the toolbar has exactly one Pyro button (got %r)"
                     % (area, [plain_label(b) for b in buttons])):
            return None
        button = pyro[0]
        check(not button.icon().isNull(), "%s: the Pyro button draws an icon" % area)
        _, pyro_menu = top_level("Pyro")
        check(pyro_menu is not None and ptr(gt.menu_of(button)) == ptr(pyro_menu),
              "%s: the Pyro button pops up the top-level Pyro menu" % area)
        names = [plain_label(b) for b in buttons]
        if "VDB" in names:
            check(names.index("Pyro") == names.index("VDB") + 1, "%s: Pyro sits right after VDB" % area)
        if "Particles" in names:
            check(names.index("Pyro") < names.index("Particles"), "%s: Pyro sits before Particles" % area)
        return button

    def steps():
        ok = yield ("until", lambda: len(gui_widgets()) > 0 and mode_button_up(gui_widgets()[0]), STARTUP_TIMEOUT_S)
        require(ok, "the main window and its toolbar are up")
        gui = gui_widgets()[0]
        app = NatronGui.natron.getGuiInstance(0)
        require(app is not None, "natron.getGuiInstance(0) returns the main window's app")
        gt.close_all_panels()

        gt.section("registration")
        registered = set(NatronGui.natron.getPluginIDs())
        missing = [i for i in PYRO_NODES if i not in registered]
        require(not missing, "every pyro node is registered", repr(missing))

        gt.section("menu")
        pyro_action, pyro_menu = top_level("Pyro")
        require(pyro_menu is not None, "the nodes menu has a top-level Pyro entry")
        got = [a.property(PROP_ID) for a in pyro_menu.actions() if owned(a) and gt.menu_of(a) is None]
        check(sorted(got) == sorted(PYRO_NODES + PYRO_TOOLSETS),
              "Pyro lists %r (got %r)" % (sorted(PYRO_NODES + PYRO_TOOLSETS), sorted(got)))
        check(not [a for a in pyro_menu.actions() if owned(a) and gt.menu_of(a) is not None],
              "Pyro has no submenus")
        check(not pyro_action.icon().isNull(), "the Pyro menu entry has an icon")
        _, vdb_menu = top_level("VDB")
        require(vdb_menu is not None, "the nodes menu has a VDB entry")
        vdb_subs = [a for a in vdb_menu.actions() if owned(a) and gt.menu_of(a) is not None]
        check(not [a for a in vdb_subs if a.property(PROP_GROUPING) == "Pyro" or "Pyro" in a.text()],
              "VDB has no Pyro submenu")
        vdb_ids = [a.property(PROP_ID) for a in vdb_menu.actions() if owned(a) and gt.menu_of(a) is None]
        check(not set(vdb_ids) & set(PYRO_NODES), "VDB lists no pyro node (got %r)" % vdb_ids)
        icons = set()
        for a in NatronGui.natron.nodesMenu().actions():
            if owned(a) and gt.menu_of(a) is not None and a.property(PROP_GROUPING) != "Pyro":
                icons.add(icon_bytes(a.icon()))
        check(icon_bytes(pyro_action.icon()) not in icons, "the Pyro icon differs from every other group's icon")

        gt.section("universal")
        app.setToolbarMode("universal")
        yield ("sleep", SETTLE_MS)
        button = check_mode("universal", gui)
        gt.shot("m881-toolbar-universal.png")
        if button is not None:
            shoot_menu(button, "m881-pyro-menu-universal.png")
            yield ("sleep", SETTLE_MS * 2)

        gt.section("geometry")
        app.setToolbarMode("geometry")
        yield ("sleep", SETTLE_MS)
        button = check_mode("geometry", gui)
        gt.shot("m881-toolbar-geometry.png")
        if button is not None:
            shoot_menu(button, "m881-pyro-menu-geometry.png")
            yield ("sleep", SETTLE_MS * 2)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
