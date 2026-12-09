"""The left toolbar's mode button switches between the Universal, USD and Geometry modes.

The mode button is the toolbar's first widget, its icon and tooltip ("Toolbar Mode: USD" and so on)
follow the mode, and its menu holds one checkable action per mode with only the current one
checked. In Universal mode the toolbar has one button per plug-in grouping of the nodes menu, in
its order; in USD or Geometry mode it has one button per submenu of that grouping, popping up that
submenu and titled with it, then an "Other" button for the nodes directly in the grouping, if any.
Geometry mode then also has the VDB and Particles groupings' buttons, in that order; USD mode has
neither.

A fresh profile, as the GUI harness's throwaway HOME is, starts in Universal mode.

The modes are switched through the mode button's menu and through GuiApp.setToolbarMode(), which
raises ValueError on an unknown name and leaves the mode alone. A switch is saved in the settings
(nodeToolbarMode, also in Natron.conf), and a window opened afterwards starts in the saved mode.
The script sets Universal again before it ends. Screenshots of each mode and of the mode menu go to
$NATRON_GUI_TEST_OUT/toolbar-mode-*.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/toolbar_modes.py [natron-binary]
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 240

PROP_OWNED = "natronPluginOwned"
PROP_GROUPING = "natronGrouping"
MODE_BUTTON = "toolbarModeButton"
ICON_SIZE = 24
EXTRA_GROUPINGS = {"Geometry": ["VDB", "Particles"]}

MODES = [("universal", "Universal", None), ("usd", "USD", "USD"), ("geometry", "Geometry", "Geometry")]

try:
    import NatronEngine
    import NatronGui
    import shiboken6
    from PySide6.QtCore import QMetaObject, QSettings, Qt, QTimer
    from PySide6.QtWidgets import QApplication, QMenu, QToolBar

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def ptr(obj):
        return shiboken6.getCppPointer(obj)[0]

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def plain_title(menu):
        return menu.title().replace("&&", "&")

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def toolbox_of(gui):
        # AutoHideToolBar has no Q_OBJECT, so its class name reads as QToolBar; it is the
        # window's only toolbar.
        bars = gui.findChildren(QToolBar)
        _held.extend(bars)
        return bars[0] if bars else None

    def toolbox_widgets(gui):
        bar = toolbox_of(gui)
        if bar is None:
            return []
        widgets = []
        for a in bar.actions():
            w = bar.widgetForAction(a)
            if w is not None:
                widgets.append(w)
        _held.extend(widgets)
        return widgets

    def mode_button(gui):
        for w in toolbox_widgets(gui):
            if w.objectName() == MODE_BUTTON:
                return w
        return None

    def node_buttons(gui):
        return [w for w in toolbox_widgets(gui)
                if w.objectName() != MODE_BUTTON and hasattr(w, "menu") and gt.menu_of(w) is not None]

    def mode_actions(gui):
        button = mode_button(gui)
        if button is None or gt.menu_of(button) is None:
            return []
        actions = [a for a in gt.menu_of(button).actions() if not a.isSeparator()]
        _held.extend(actions)
        return actions

    def top_level(grouping):
        for a in NatronGui.natron.nodesMenu().actions():
            if owned(a) and gt.menu_of(a) is not None and a.property(PROP_GROUPING) == grouping:
                return gt.menu_of(a)
        return None

    def icon_bytes(icon):
        return icon.pixmap(ICON_SIZE, ICON_SIZE).toImage().constBits().tobytes()

    def saved_mode():
        return NatronEngine.natron.getSettings().getParam("nodeToolbarMode").getValue()

    def check_mode(area, gui, gui_app, name, label, grouping):
        check(gui_app.getToolbarMode() == name, "%s: getToolbarMode() is %r (got %r)" % (area, name, gui_app.getToolbarMode()))
        widgets = toolbox_widgets(gui)
        button = mode_button(gui)
        if not check(button is not None, "%s: the toolbar has the mode button" % area):
            return
        check(bool(widgets) and ptr(widgets[0]) == ptr(button), "%s: the mode button is the toolbar's first widget" % area)
        check("Toolbar Mode: " + label in (button.toolTip() or ""),
              "%s: the mode button's tooltip reads Toolbar Mode: %s (got %r)" % (area, label, button.toolTip()))
        check(not button.icon().isNull(), "%s: the mode button draws an icon" % area)
        actions = mode_actions(gui)
        check([a.text() for a in actions] == ["Toolbar Mode: " + l for _, l, _ in MODES],
              "%s: the mode menu lists the three modes (got %r)" % (area, [a.text() for a in actions]))
        check(all(a.isCheckable() for a in actions), "%s: the mode actions are checkable" % area)
        check([a.isChecked() for a in actions] == [n == name for n, _, _ in MODES],
              "%s: only the %s action is checked" % (area, label))

        buttons = node_buttons(gui)
        if grouping is None:
            menus = [gt.menu_of(a) for a in NatronGui.natron.nodesMenu().actions()
                     if owned(a) and gt.menu_of(a) is not None]
            check([ptr(gt.menu_of(b)) for b in buttons] == [ptr(m) for m in menus],
                  "%s: one button per plug-in grouping, in the nodes menu's order (%d buttons, %d groupings)"
                  % (area, len(buttons), len(menus)))
            return
        extras = EXTRA_GROUPINGS.get(grouping, [])
        extra_menus = [top_level(g) for g in extras]
        for g, m in zip(extras, extra_menus):
            check(m is not None, "%s: the nodes menu has a %s grouping" % (area, g))
        extra_menus = [m for m in extra_menus if m is not None]
        if extra_menus:
            tail = buttons[-len(extra_menus):]
            check([ptr(gt.menu_of(b)) for b in tail] == [ptr(m) for m in extra_menus],
                  "%s: the last buttons pop up the %s groupings, in that order" % (area, ", ".join(extras)))
            for b, g in zip(tail, extras):
                check(g in (b.toolTip() or ""), "%s: the %s button's tooltip names it (got %r)" % (area, g, b.toolTip()))
                check(not b.icon().isNull(), "%s: the %s button draws an icon" % (area, g))
            buttons = buttons[:-len(extra_menus)]
        else:
            all_extra = [ptr(top_level(g)) for g in ("VDB", "Particles") if top_level(g) is not None]
            check(not set(ptr(gt.menu_of(b)) for b in buttons) & set(all_extra),
                  "%s: no VDB or Particles button" % area)
        category = top_level(grouping)
        if not check(category is not None, "%s: the nodes menu has a %s grouping" % (area, grouping)):
            return
        entries = [a for a in category.actions() if not a.isSeparator()]
        submenus = [gt.menu_of(a) for a in entries if gt.menu_of(a) is not None]
        leaves = [a for a in entries if gt.menu_of(a) is None]
        check(len(submenus) > 0, "%s: the %s grouping has submenus" % (area, grouping))
        expected = len(submenus) + (1 if leaves else 0)
        check(len(buttons) == expected, "%s: %d buttons for %d submenus%s (got %d)"
              % (area, expected, len(submenus), " and Other" if leaves else "", len(buttons)))
        for b, m in zip(buttons, submenus):
            check(ptr(gt.menu_of(b)) == ptr(m), "%s: the %s button pops up the %s submenu" % (area, plain_title(m), plain_title(m)))
            check(plain_title(m) in (b.toolTip() or ""),
                  "%s: the %s button's tooltip names it (got %r)" % (area, plain_title(m), b.toolTip()))
            check(not b.icon().isNull(), "%s: the %s button draws an icon" % (area, plain_title(m)))
        if leaves and len(buttons) == expected:
            other = buttons[-1]
            check("Other" in (other.toolTip() or ""), "%s: the last button is Other (got %r)" % (area, other.toolTip()))
            check([ptr(a) for a in gt.menu_of(other).actions()] == [ptr(a) for a in leaves],
                  "%s: Other lists the nodes directly in %s" % (area, grouping))
        else:
            report("NOTE %s: the %s grouping has no nodes outside its submenus" % (area, grouping))

    def rebuild_toolbox(gui):
        # nodesMenuRebuilt belongs to the application manager, which Python cannot reach, so this
        # calls the window slot that signal is connected to. Rebuilding the nodes menu itself would
        # repopulate it from the plug-in registry and undo any edit made to it here.
        before = [ptr(b) for b in node_buttons(gui)]
        require(QMetaObject.invokeMethod(gui, "rebuildNodesToolBox", Qt.DirectConnection),
                "the window's rebuildNodesToolBox slot ran")
        after = [ptr(b) for b in node_buttons(gui)]
        check(not set(before) & set(after), "the rebuild replaced every node button")
        QApplication.processEvents()

    def open_popups():
        return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

    def shoot_mode_menu(button, name):
        def grab_popup():
            if open_popups():
                gt.shot(name)
            for p in open_popups():
                p.close()

        QTimer.singleShot(SETTLE_MS, grab_popup)
        QTimer.singleShot(SETTLE_MS + 3000, lambda: [p.close() for p in open_popups()])
        button.showMenu()
        QApplication.processEvents()

    def steps():
        ok = yield ("until", lambda: len(gui_widgets()) > 0 and mode_button(gui_widgets()[0]) is not None,
                    STARTUP_TIMEOUT_S)
        require(ok, "the main window and its toolbar's mode button are up")
        main_gui = gui_widgets()[0]
        main_app = NatronGui.natron.getGuiInstance(0)
        require(main_app is not None, "natron.getGuiInstance(0) returns the main window's app")
        gt.close_all_panels()
        gt.section("startup")
        check(saved_mode() == "universal", "startup: a fresh profile's nodeToolbarMode is universal (got %r)" % saved_mode())
        check_mode("startup", main_gui, main_app, *MODES[0])
        main_app.setToolbarMode("universal")
        yield ("sleep", SETTLE_MS)

        gt.section("universal")
        check_mode("universal", main_gui, main_app, *MODES[0])
        check(saved_mode() == "universal", "universal: nodeToolbarMode is universal (got %r)" % saved_mode())
        gt.shot("toolbar-mode-universal.png")
        shoot_mode_menu(mode_button(main_gui), "toolbar-mode-menu.png")
        yield ("sleep", SETTLE_MS)

        icons = {"universal": icon_bytes(mode_button(main_gui).icon())}
        for name, label, grouping in MODES[1:]:
            gt.section(name + " from the menu")
            action = next((a for a in mode_actions(main_gui) if a.text() == "Toolbar Mode: " + label), None)
            if not check(action is not None, "the mode menu has Toolbar Mode: %s" % label):
                continue
            action.trigger()
            yield ("sleep", SETTLE_MS)
            check_mode(name, main_gui, main_app, name, label, grouping)
            check(saved_mode() == name, "%s: nodeToolbarMode is %s (got %r)" % (name, name, saved_mode()))
            icons[name] = icon_bytes(mode_button(main_gui).icon())
            gt.shot("toolbar-mode-%s.png" % name)
        check(len(set(icons.values())) == len(icons), "the mode button draws a different icon in each mode")

        gt.section("python")
        main_app.setToolbarMode("usd")
        yield ("sleep", SETTLE_MS)
        check_mode("setToolbarMode usd", main_gui, main_app, *MODES[1])
        raised = False
        try:
            main_app.setToolbarMode("bogus")
        except ValueError:
            raised = True
        check(raised, "setToolbarMode('bogus') raises ValueError")
        check(main_app.getToolbarMode() == "usd", "a refused name leaves the mode at usd (got %r)" % main_app.getToolbarMode())
        main_app.setToolbarMode("geometry")
        yield ("sleep", SETTLE_MS)
        check_mode("setToolbarMode geometry", main_gui, main_app, *MODES[2])

        gt.section("nodes menu rebuilt")
        rebuild_toolbox(main_gui)
        yield ("sleep", SETTLE_MS)
        check_mode("rebuilt geometry", main_gui, main_app, *MODES[2])
        check(saved_mode() == "geometry", "a rebuild keeps nodeToolbarMode at geometry (got %r)" % saved_mode())
        window_actions = [ptr(a) for a in main_gui.actions()]
        for a in mode_actions(main_gui):
            check(ptr(a) in window_actions, "%s is also an action of the window, so its shortcut works with the menu closed" % a.text())
            check(a.shortcut().isEmpty(), "%s has no key bound by default (got %r)" % (a.text(), a.shortcut().toString()))

        gt.section("category without submenus")
        category = top_level("Geometry")
        require(category is not None, "the nodes menu has a Geometry grouping")
        entries = list(category.actions())
        _held.extend(entries)
        submenu_actions = [a for a in entries if gt.menu_of(a) is not None]
        require(len(submenu_actions) > 0, "the Geometry grouping has submenus to take away")
        for a in entries:
            category.removeAction(a)
        for a in entries:
            if a not in submenu_actions:
                category.addAction(a)
        try:
            rebuild_toolbox(main_gui)
            yield ("sleep", SETTLE_MS)
            check(main_app.getToolbarMode() == "geometry",
                  "the fallback keeps the saved mode (got %r)" % main_app.getToolbarMode())
            check(saved_mode() == "geometry", "the fallback keeps nodeToolbarMode at geometry (got %r)" % saved_mode())
            groupings = [gt.menu_of(a) for a in NatronGui.natron.nodesMenu().actions()
                         if owned(a) and gt.menu_of(a) is not None]
            check([ptr(gt.menu_of(b)) for b in node_buttons(main_gui)] == [ptr(m) for m in groupings],
                  "the fallback shows one button per plug-in grouping")
            button = mode_button(main_gui)
            check("showing every category" in (button.toolTip() or ""),
                  "the mode button's tooltip says every category is showing (got %r)" % button.toolTip())
            check(icon_bytes(button.icon()) == icons["universal"], "the mode button draws the Universal icon during the fallback")
            check([a.isChecked() for a in mode_actions(main_gui)] == [n == "geometry" for n, _, _ in MODES],
                  "the Geometry action stays checked during the fallback")
        finally:
            for a in entries:
                category.removeAction(a)
            for a in entries:
                category.addAction(a)
        rebuild_toolbox(main_gui)
        yield ("sleep", SETTLE_MS)
        check_mode("fallback over", main_gui, main_app, *MODES[2])
        check("showing every category" not in (mode_button(main_gui).toolTip() or ""),
              "the tooltip drops the fallback note once the submenus are back")

        gt.section("saved")
        check(saved_mode() == "geometry", "nodeToolbarMode is geometry (got %r)" % saved_mode())
        store = QSettings("INRIA", "Natron")
        store.sync()
        stored = str(store.value("nodeToolbarMode"))
        check(stored == "geometry", "Natron.conf holds nodeToolbarMode=geometry (got %r in %s)" % (stored, store.fileName()))

        gt.section("new window")
        second = main_app.newProject()
        require(second is not None, "newProject() opened a second window")
        ok = yield ("until", lambda: len(gui_widgets()) >= 2 and all(mode_button(g) is not None for g in gui_widgets()),
                    STARTUP_TIMEOUT_S)
        require(ok, "the second window and its mode button are up")
        yield ("sleep", SETTLE_MS)
        second_gui = next(g for g in gui_widgets() if ptr(g) != ptr(main_gui))
        second_app = NatronGui.natron.getGuiInstance(second.getAppID())
        require(second_app is not None, "natron.getGuiInstance() returns the second window's app")
        check_mode("window 2", second_gui, second_app, *MODES[2])

        second_app.setToolbarMode("universal")
        main_app.setToolbarMode("universal")
        yield ("sleep", SETTLE_MS)
        check(saved_mode() == "universal", "the script leaves nodeToolbarMode at universal (got %r)" % saved_mode())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
