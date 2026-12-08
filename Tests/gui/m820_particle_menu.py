"""Checks the order of the nodes menu's 3D/Particles submenu and the contents of its Forces submenu.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/m820_particle_menu.py

Sections:
  - registry: every particle plug-in the menu should list is registered;
  - particles: the 3D/Particles submenu's plug-in-owned entries are, in order, the ParticleLoop pair
    action, ParticleEmit, ParticleEmitImage, the Forces submenu, ParticleInteract, ParticleCollide,
    ParticleKill, ParticleWrangle, ParticleRender; neither ParticleLoopBegin nor ParticleLoopEnd
    is listed, and no force node sits directly under it;
  - loop: the Loop submenu lists ParticleLoopBegin and ParticleLoopEnd, each with an icon;
  - forces: the Forces submenu lists exactly the seven force nodes, by text, and nothing else;
  - icons: every plug-in-owned entry in both submenus (the ParticleLoop pair action included), the
    Forces submenu entry and the Particles submenu entry in 3D have a non-null icon.

Shots: m820-particles-menu.png (the open Particles submenu), m820-forces-menu.png (the open Forces
submenu).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 120

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
PROP_LOOP_PAIR = "natronLoopPair"

PARTICLES_PATH = ["3D", "Particles"]
FORCES_GROUPING = "Forces"
LOOP_PAIR = "ParticleLoop"

FORCE_IDS = [
    "ParticleAttract", "ParticleAxisForce", "ParticleCurlNoise", "ParticleDrag", "ParticleForce",
    "ParticleSpeedLimit", "ParticleWind",
]
# Plug-in entries are keyed by ID, the pair action by "pair:<kind>" and a submenu by "menu:<grouping>".
PARTICLES_ORDER = [
    "pair:" + LOOP_PAIR, "ParticleEmit", "ParticleEmitImage", "menu:" + FORCES_GROUPING, "ParticleInteract",
    "ParticleCollide", "ParticleKill", "ParticleWrangle", "ParticleRender",
]
LOOP_PATH = ["Loop"]
LOOP_PLUGIN_IDS = ["ParticleLoopBegin", "ParticleLoopEnd"]

try:
    import NatronGui
    from PySide6.QtCore import QPoint
    from PySide6.QtWidgets import QApplication, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def submenu_named(menu, grouping):
        for a in menu.actions():
            if owned(a) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                return gt.menu_of(a)
        return None

    def menu_at(path):
        menu = NatronGui.natron.nodesMenu()
        for grouping in path:
            if menu is None:
                return None
            menu = submenu_named(menu, grouping)
        return menu

    def entry_key(action):
        if gt.menu_of(action) is not None:
            return "menu:" + str(action.property(PROP_GROUPING))
        pair = action.property(PROP_LOOP_PAIR)
        if pair:
            return "pair:" + str(pair)
        return str(action.property(PROP_ID))

    def owned_entries(menu):
        return [a for a in menu.actions() if owned(a)]

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def close_popups():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if not isinstance(popup, QMenu):
                return
            popup.close()
            QApplication.processEvents()

    def show_and_shoot(menu, name):
        # showMenu() would run the menu's modal loop and block this step; popup() returns at once.
        menu.popup(QPoint(200, 200))
        yield ("sleep", SETTLE_MS)
        check(menu.isVisible(), "%s opens" % name)
        gt.shot(name)
        menu.close()
        close_popups()
        yield ("sleep", SETTLE_MS)

    def steps():
        ok = yield ("until", lambda: bool(gui_widgets()), STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("registry")
        registered = set(NatronGui.natron.getPluginIDs())
        wanted = [k for k in PARTICLES_ORDER if ":" not in k] + FORCE_IDS + LOOP_PLUGIN_IDS
        missing = [i for i in wanted if i not in registered]
        require(not missing, "every particle plug-in is registered", repr(missing))

        gt.section("particles")
        particles = menu_at(PARTICLES_PATH)
        require(particles is not None, "the nodes menu has a 3D/Particles submenu")
        entries = owned_entries(particles)
        keys = [entry_key(a) for a in entries]
        report("NOTE 3D/Particles entries: %r" % keys)
        check(keys == PARTICLES_ORDER, "3D/Particles lists its entries in loop-building order (got %r)" % keys)
        texts = [a.text() for a in entries]
        check(texts[:1] == [LOOP_PAIR], "the first entry is the %s pair action (got %r)" % (LOOP_PAIR, texts[:1]))
        stray = sorted(set(keys) & (set(FORCE_IDS) | set(LOOP_PLUGIN_IDS)))
        check(not stray, "no force node is listed directly under 3D/Particles (%r)" % stray)
        yield from show_and_shoot(particles, "m820-particles-menu.png")

        gt.section("loop")
        loop = menu_at(LOOP_PATH)
        require(loop is not None, "the nodes menu has a Loop submenu")
        loop_entries = owned_entries(loop)
        loop_keys = [entry_key(a) for a in loop_entries]
        report("NOTE Loop entries: %r" % loop_keys)
        for plugin_id in LOOP_PLUGIN_IDS:
            check(loop_keys.count(plugin_id) == 1, "the Loop menu lists %s once (got %r)" % (plugin_id, loop_keys))

        gt.section("forces")
        forces = submenu_named(particles, FORCES_GROUPING)
        require(forces is not None, "3D/Particles has a Forces submenu")
        force_entries = owned_entries(forces)
        force_keys = [entry_key(a) for a in force_entries]
        report("NOTE Forces entries: %r" % force_keys)
        check(force_keys == FORCE_IDS, "Forces lists exactly the seven force nodes, by text (got %r)" % force_keys)
        force_texts = [a.text() for a in force_entries]
        check(force_texts == sorted(force_texts), "the Forces entries are sorted by text (got %r)" % force_texts)
        yield from show_and_shoot(forces, "m820-forces-menu.png")

        gt.section("icons")
        three_d = menu_at(PARTICLES_PATH[:1])
        require(three_d is not None, "the nodes menu has a 3D submenu")
        for parent, grouping in ((three_d, PARTICLES_PATH[1]), (particles, FORCES_GROUPING)):
            holder = [a for a in parent.actions()
                      if owned(a) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None]
            check(len(holder) == 1 and not holder[0].icon().isNull(), "the %s submenu entry has an icon" % grouping)
        for a in entries + force_entries:
            check(not a.icon().isNull(), "%s has an icon" % entry_key(a))
        for plugin_id in LOOP_PLUGIN_IDS:
            action = [a for a in loop_entries if entry_key(a) == plugin_id]
            check(len(action) == 1 and not action[0].icon().isNull(), "%s has an icon in the Loop menu" % plugin_id)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
