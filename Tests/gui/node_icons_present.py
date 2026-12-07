"""Every native node's entry in the nodes menu draws an icon.

The native plug-in IDs are read from the NodeSpec literals under Engine/Nodes (Python has no view of
the native registry): every spec with an .id that is not internal-use-only, its PLUGINID_* macro
resolved through the #defines under Engine. No nodes-menu action of such an ID that is registered in
this build may have a null icon; IDs the menu does not list (deprecated or hidden nodes) are
reported. KNOWN_MISSING lists the native nodes that have no icon yet; they are reported, not failed,
and an entry that has gained an icon is reported as stale. The Geometry menu is opened and saved to
$NATRON_GUI_TEST_OUT/node-icons-geometry.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/node_icons_present.py [natron-binary]
"""
import os
import re
import sys
import traceback
from pathlib import Path

ROOT = Path(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()))
sys.path.insert(0, str(ROOT / "Tests" / "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
WATCHDOG_S = 120

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"

KNOWN_MISSING = frozenset({
    "AddLayers", "AppendClip", "GeoForEachBegin", "GeoForEachEnd", "GeoSolverBegin", "GeoSolverEnd",
    "LoopBegin", "LoopEnd", "MetadataCompare", "MetadataContribute", "MetadataCopy", "MetadataModify",
    "MetadataRemove", "MetadataTimeCode", "MetadataView", "OCIOCDLTransform", "OCIOColorSpace",
    "OCIODisplay", "OCIOFileTransform", "OCIOLookTransform", "Read", "RemoveLayers", "Shuffle",
    "ShuffleCopy", "TypedPassthrough", "VDBAnalysis", "VDBCombine", "VDBConvert", "VDBFromParticles",
    "VDBFromPolygons", "VDBRead", "VDBRename", "VDBResample", "VDBReshapeSDF", "VDBSmoothSDF",
    "VDBWrite", "VolumeWrangle",
})

SPEC_BLOCK = re.compile(r"NodeSpec\s+\w+\s*=\s*\{(.*?)\n\s*\};", re.S)
SPEC_ID = re.compile(r"\.id\s*=\s*([A-Z_0-9]+|\"[^\"]+\")")
SPEC_INTERNAL = re.compile(r"\.internal\s*=\s*true")
PLUGINID_DEFINE = re.compile(r'#define\s+(PLUGINID_\w+)\s+"([^"]+)"')


def native_plugin_ids():
    """(resolved IDs, unresolved (file, token) pairs) of the non-internal NodeSpec literals."""
    defines = {}
    for f in (ROOT / "Engine").rglob("*.h"):
        for m in PLUGINID_DEFINE.finditer(f.read_text(errors="ignore")):
            defines[m.group(1)] = m.group(2)
    ids, unresolved = set(), []
    for f in sorted((ROOT / "Engine" / "Nodes").rglob("*")):
        if f.suffix not in (".h", ".cpp"):
            continue
        for m in SPEC_BLOCK.finditer(f.read_text(errors="ignore")):
            body = m.group(1)
            idm = SPEC_ID.search(body)
            if idm is None or SPEC_INTERNAL.search(body):
                continue
            token = idm.group(1)
            pid = token.strip('"') if token.startswith('"') else defines.get(token)
            if pid is None:
                unresolved.append((f.name, token))
            else:
                ids.add(pid)
    return ids, unresolved


try:
    import NatronGui
    from PySide6.QtCore import QPoint
    from PySide6.QtWidgets import QApplication, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def plugin_actions(menu, found):
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                plugin_actions(sub, found)
            elif a.property(PROP_ID):
                found.setdefault(str(a.property(PROP_ID)), []).append(a)
        return found

    def steps():
        ok = yield ("until", lambda: len([w for w in gt.widgets_of("Gui") if w.isVisible()]) > 0, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("native plug-ins")
        native, unresolved = native_plugin_ids()
        require(len(native) > 100, "the NodeSpec scan finds the native nodes (%d)" % len(native))
        check(not unresolved, "every NodeSpec id resolves to a plug-in ID (unresolved %r)" % unresolved)
        registered = set(NatronGui.natron.getPluginIDs())
        expected = sorted(native & registered)
        report("NOTE %d native nodes registered, %d native IDs not in this build: %r"
               % (len(expected), len(native - registered), sorted(native - registered)))

        gt.section("menu icons")
        menu = NatronGui.natron.nodesMenu()
        require(menu is not None, "natron.nodesMenu() returns a menu")
        actions = plugin_actions(menu, {})
        absent = [pid for pid in expected if pid not in actions]
        report("NOTE registered native nodes with no nodes-menu entry: %r" % absent)
        require(len(absent) < len(expected), "the nodes menu lists native nodes")
        iconless = sorted(pid for pid in expected if pid in actions and any(a.icon().isNull() for a in actions[pid]))
        unexpected = [pid for pid in iconless if pid not in KNOWN_MISSING]
        check(not unexpected, "every native node's menu entry has an icon (iconless %r)" % unexpected)
        known = [pid for pid in iconless if pid in KNOWN_MISSING]
        report("NOTE native nodes known to have no icon yet: %r" % known)
        stale = sorted(pid for pid in KNOWN_MISSING if pid in actions and pid not in iconless)
        if stale:
            report("NOTE KNOWN_MISSING entries that now have an icon: %r" % stale)

        gt.section("shot")
        geo_menu = None
        for a in menu.actions():
            if a.property(PROP_OWNED) and a.property(PROP_GROUPING) == "Geometry" and gt.menu_of(a) is not None:
                geo_menu = gt.menu_of(a)
        if geo_menu is None:
            report("NOTE no Geometry menu to photograph")
        else:
            # popup() returns at once and leaves the menu open for the shot; exec() would block this step.
            geo_menu.popup(QPoint(100, 100))
            yield ("sleep", SETTLE_MS)
            gt.shot("node-icons-geometry.png")
            geo_menu.close()
            popup = QApplication.activePopupWidget()
            if isinstance(popup, QMenu):
                popup.close()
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
