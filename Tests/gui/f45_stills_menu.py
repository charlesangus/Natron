"""Checks the Stills toolbar menu.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/f45_stills_menu.py

Asserts:
  - the toolbox has a Stills button with an icon;
  - its menu lists exactly the photo tools in STILLS_IDS and has no submenu, so no Raw submenu;
  - the top-level Raw menu still lists the Raw stages in RAW_STAGE_IDS, and none of its nodes is
    listed under Stills;
  - every one of those nodes is still listed in its own menu outside Stills;
  - the tab menu lists none of the Stills entries, so each node shows there once;
  - choosing StillsOrient from the Stills menu creates a StillsOrient node.

Shot: stills_menu.png (the open Stills menu).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
CREATE_TIMEOUT_S = 15.0
SETTLE_MS = 500
WATCHDOG_S = 180

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
PROP_ALIAS = "natronMenuAlias"

STILLS = "Stills"
RAW = "Raw"
STILLS_IDS = [
    "ColorBalanceRGB", "ColorEqualizer", "ToneEqualizer", "AutoStraighten", "LensCorrect",
    "NeuralUpscale", "StillsCrop", "StillsOrient", "RenderOutput",
]
RAW_STAGE_IDS = [
    "RawPrepare", "RawTemperature", "RawHighlights", "RawDemosaic", "RawInputColor", "RawColorCalibration",
]

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtWidgets import QApplication, QMenu, QToolBar

    import guitest as gt
    from guitest import check, report, require

    import tabtabtab_natron

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # PySide frees a child wrapper with its parent wrapper, so every widget the script looks up is
    # kept referenced for the whole run.
    _held = []

    def leaves_of(menu):
        found = []
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                found.extend(leaves_of(sub))
            elif a.property(PROP_ID):
                found.append(a)
        return found

    def submenu_of(menu, title):
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None and a.property(PROP_GROUPING) == title:
                _held.append(a)
                return sub
        return None

    def top_menu(grouping):
        for a in NatronGui.natron.nodesMenu().actions():
            if a.property(PROP_OWNED) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                _held.append(a)
                return gt.menu_of(a)
        return None

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def toolbox_buttons(gui):
        bars = gui.findChildren(QToolBar)
        if not bars:
            return []
        _held.extend(bars)
        buttons = []
        for a in bars[0].actions():
            w = bars[0].widgetForAction(a)
            if w is not None and hasattr(w, "menu") and gt.menu_of(w) is not None:
                buttons.append(w)
        _held.extend(buttons)
        return buttons

    def button_for(buttons, grouping):
        for b in buttons:
            if gt.menu_of(b).menuAction().property(PROP_GROUPING) == grouping:
                return b
        return None

    def nodes_of(plugin_id):
        return [n for n in app.getChildren() if n.getPluginID() == plugin_id]

    def close_popups():
        popup = QApplication.activePopupWidget()
        while isinstance(popup, QMenu):
            popup.close()
            popup = QApplication.activePopupWidget()

    def steps():
        ok = yield ("until", lambda: bool(gui_widgets()), STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gui = gui_widgets()[0]
        _held.append(gui)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("Stills toolbar")
        registered = set(NatronGui.natron.getPluginIDs())
        missing = [i for i in STILLS_IDS if i not in registered]
        require(not missing, "every Stills tool is registered", repr(missing))

        buttons = toolbox_buttons(gui)
        report("NOTE toolbox groupings: %r" %
               [gt.menu_of(b).menuAction().property(PROP_GROUPING) for b in buttons])
        stills_button = button_for(buttons, STILLS)
        require(stills_button is not None, "the toolbox has a Stills button")
        check(not stills_button.icon().isNull(), "the Stills button has an icon")
        stills_menu = gt.menu_of(stills_button)
        _held.append(stills_menu)

        raw_menu = top_menu(RAW)
        require(raw_menu is not None, "the nodes menu has a Raw menu")
        raw_ids = sorted(set(a.property(PROP_ID) for a in leaves_of(raw_menu)))
        require(bool(raw_ids), "the Raw menu lists nodes")

        missing_stages = sorted(set(RAW_STAGE_IDS) - set(raw_ids))
        check(not missing_stages, "the Raw menu lists the Raw stages (missing %r)" % missing_stages)

        check(submenu_of(stills_menu, RAW) is None, "the Stills menu has no Raw submenu")
        submenus = [a.property(PROP_GROUPING) for a in stills_menu.actions() if gt.menu_of(a) is not None]
        check(not submenus, "the Stills menu has no submenu (%r)" % submenus)
        raw_in_stills = sorted(set(a.property(PROP_ID) for a in leaves_of(stills_menu)) & set(raw_ids))
        check(not raw_in_stills, "the Stills menu lists no Raw node (%r)" % raw_in_stills)

        direct = sorted(a.property(PROP_ID) for a in stills_menu.actions()
                        if gt.menu_of(a) is None and a.property(PROP_ID))
        check(direct == sorted(STILLS_IDS), "the Stills menu lists exactly the photo tools (extra %r, missing %r)" %
              (sorted(set(direct) - set(STILLS_IDS)), sorted(set(STILLS_IDS) - set(direct))))

        elsewhere = set()
        for a in NatronGui.natron.nodesMenu().actions():
            sub = gt.menu_of(a)
            if sub is None or a.property(PROP_GROUPING) == STILLS:
                continue
            elsewhere.update(x.property(PROP_ID) for x in leaves_of(sub))
        stranded = sorted(set(STILLS_IDS) - elsewhere)
        check(not stranded, "every Stills tool is still listed in its own menu (%r)" % stranded)

        stills_action = stills_menu.menuAction()
        _held.append(stills_action)
        check(bool(stills_action.property(PROP_ALIAS)), "the Stills menu is marked as a menu of aliases")

        gt.section("Tab menu")
        tabtabtab_natron.invalidate_items()
        items, _ = tabtabtab_natron._node_items()
        paths = [str(item['menupath']) for item in items]
        in_stills = [p for p in paths if p.split("/", 1)[0] == STILLS]
        check(not in_stills, "the tab menu lists no Stills entry (%r)" % in_stills[:5])
        counts = {}
        for item in items:
            plugin_id = item['menuobj'].property(PROP_ID)
            if plugin_id in STILLS_IDS:
                counts[plugin_id] = counts.get(plugin_id, 0) + 1
        for plugin_id in STILLS_IDS:
            check(counts.get(plugin_id, 0) == 1, "the tab menu lists %s once (got %d)" %
                  (plugin_id, counts.get(plugin_id, 0)))

        gt.section("Stills menu")
        stills_menu.popup(stills_button.mapToGlobal(stills_button.rect().bottomLeft()))
        yield ("sleep", SETTLE_MS)
        check(stills_menu.isVisible(), "the Stills menu opens from its button")
        gt.shot("stills_menu.png")
        close_popups()
        yield ("sleep", SETTLE_MS)

        orient_action = next((a for a in stills_menu.actions() if a.property(PROP_ID) == "StillsOrient"), None)
        require(orient_action is not None, "the Stills menu has StillsOrient")
        _held.append(orient_action)
        before = len(nodes_of("StillsOrient"))
        orient_action.trigger()
        ok = yield ("until", lambda: len(nodes_of("StillsOrient")) > before, CREATE_TIMEOUT_S)
        check(ok, "choosing StillsOrient from the Stills menu creates a StillsOrient node")

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
