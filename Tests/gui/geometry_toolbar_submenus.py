"""The Geometry toolbar category holds only submenus: Create, Modify, Combine, Script, I/O and USD, in
that order, each holding exactly its geometry nodes and none nested further. Every submenu has an
icon that is not the default puzzle glyph, the six icons differ from each other and from the
Geometry entry's own icon, and the IO submenu is titled I/O. The Geometry toolbox button's popup is
saved to $NATRON_GUI_TEST_OUT/geometry-toolbar-submenus.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/geometry_toolbar_submenus.py [natron-binary]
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

SUBMENUS = [
    ("Create", ["GeoPrimitive", "GeoScatter", "GeoScatterAlign", "GeoCurve", "GeoPaintSurface", "GeoPointsFromVolume"]),
    ("Modify", ["GeoTransform", "GeoEdit", "GeoDisplace", "GeoNormals", "GeoSubdivide", "GeoUVProject",
                "GeoDelete", "GeoAttribBlur", "GeoAttribCreate", "GeoAttribDelete", "GeoAttribFromMap", "GeoAttribInterpolate", "GeoAttribNoise", "GeoAttribPromote",
                "GeoAttribRandomize", "GeoAttribTransfer", "GeoBend", "GeoCarve", "GeoClean", "GeoConnectivity",
                "GeoConvert", "GeoCurvePoints", "GeoDivide", "GeoFrustumCull", "GeoFuse", "GeoLattice", "GeoMaskBuilder", "GeoMaskByCurve",
                "GeoMaskByFeature", "GeoMaskByGeometry", "GeoMeasure", "GeoMountain", "GeoPeak", "GeoPin",
                "GeoPointDeform", "GeoPolyBevel", "GeoPolyExtrude", "GeoPolyReduce", "GeoRay", "GeoRemesh",
                "GeoResample", "GeoRevolve", "GeoSmooth", "GeoSort", "GeoTrail", "GeoTriangulate",
                "GeoAttribPaint", "GeoTexturePaint", "GeoUVEdit", "GeoUVFlatten", "GeoUVLayout", "GeoCluster", "GeoPointTransform",
                "GeoPrototypes", "GeoPrune"]),
    ("Combine", ["GeoMerge", "GeoGroup", "GeoCopyToPoints", "GeoBoolean", "GeoSweep"]),
    ("Script", ["GeoPython", "GeoKernel", "GeoKernelGraph"]),
    ("IO", ["GeoFile", "GeoFileCache", "GeoImportOBJ"]),
    ("USD", ["GeoToUSD", "USDToGeo"]),
]
DISPLAY_TITLES = {"IO": "I/O"}
ICON_SIZE = 32

try:
    import NatronGui
    import shiboken6
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication, QMenu, QToolBar

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def ptr(obj):
        return shiboken6.getCppPointer(obj)[0]

    def owned(action):
        return bool(action.property(PROP_OWNED))

    def owned_submenus(menu):
        return [(a, gt.menu_of(a)) for a in menu.actions() if owned(a) and gt.menu_of(a) is not None]

    def leaves_of(menu):
        return [a for a in menu.actions() if owned(a) and gt.menu_of(a) is None]

    def top_level(label):
        for action, sub in owned_submenus(NatronGui.natron.nodesMenu()):
            if action.property(PROP_GROUPING) == label:
                return action, sub
        return None, None

    def pixels(icon):
        return icon.pixmap(ICON_SIZE, ICON_SIZE).toImage()

    def steps():
        ok = yield ("until", lambda: len([w for w in gt.widgets_of("Gui") if w.isVisible()]) > 0, STARTUP_TIMEOUT_S)
        require(ok, "the main window is up")
        gui = [w for w in gt.widgets_of("Gui") if w.isVisible()][0]
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("registration")
        registered = set(NatronGui.natron.getPluginIDs())
        missing = sorted(i for _, ids in SUBMENUS for i in ids if i not in registered)
        require(not missing, "every geometry node is registered", repr(missing))

        gt.section("submenus")
        menu = NatronGui.natron.nodesMenu()
        require(menu is not None, "natron.nodesMenu() returns a menu")
        geo_action, geo_menu = top_level("Geometry")
        require(geo_menu is not None, "the nodes menu has a Geometry entry with a submenu")
        subs = owned_submenus(geo_menu)
        names = [a.property(PROP_GROUPING) for a, _ in subs]
        expected_names = [n for n, _ in SUBMENUS]
        check(names == expected_names, "Geometry's submenus are %r in order (got %r)" % (expected_names, names))
        check(not leaves_of(geo_menu), "Geometry holds only submenus (loose nodes %r)"
              % [a.property(PROP_ID) for a in leaves_of(geo_menu)])
        by_name = dict((a.property(PROP_GROUPING), (a, m)) for a, m in subs)
        for name, ids in SUBMENUS:
            if name not in by_name:
                check(False, "Geometry has a %s submenu" % name)
                continue
            action, sub = by_name[name]
            got = [a.property(PROP_ID) for a in leaves_of(sub)]
            check(sorted(got) == sorted(ids), "%s holds %r (extra %r, missing %r)"
                  % (name, sorted(ids), sorted(set(got) - set(ids)), sorted(set(ids) - set(got))))
            check(not owned_submenus(sub), "%s has no nested submenus" % name)
            title = DISPLAY_TITLES.get(name, name)
            check(action.text() == title, "%s is titled %r (got %r)" % (name, title, action.text()))

        gt.section("icons")
        puzzle = None
        for a, _ in owned_submenus(menu):
            if a.property(PROP_GROUPING) == "Misc":
                puzzle = pixels(a.icon()).constBits().tobytes()
        images = {}
        for name, _ in SUBMENUS:
            if name not in by_name:
                continue
            icon = by_name[name][0].icon()
            check(not icon.isNull(), "%s has an icon" % name)
            images[name] = pixels(icon).constBits().tobytes()
            if puzzle is not None:
                check(images[name] != puzzle, "%s does not draw the default puzzle icon" % name)
        check(len(set(images.values())) == len(images), "the Geometry submenus have %d different icons" % len(images))
        check(not geo_action.icon().isNull(), "the Geometry entry has an icon")
        check(pixels(geo_action.icon()).constBits().tobytes() not in set(images.values()),
              "the Geometry icon differs from its submenus' icons")

        gt.section("toolbox")
        bars = gui.findChildren(QToolBar)
        require(bool(bars), "the window has a toolbox")
        bar = bars[0]
        button = None
        for a in bar.actions():
            w = bar.widgetForAction(a)
            if w is not None and hasattr(w, "menu") and gt.menu_of(w) is not None and ptr(gt.menu_of(w)) == ptr(geo_menu):
                button = w
        require(button is not None, "the toolbox has a Geometry button whose menu is the Geometry entry")
        check(not button.icon().isNull(), "the Geometry button draws an icon")

        def open_popups():
            return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

        def grab_popup():
            if open_popups():
                gt.shot("geometry-toolbar-submenus.png")
            for p in open_popups():
                p.close()

        QTimer.singleShot(SETTLE_MS, grab_popup)
        QTimer.singleShot(SETTLE_MS + 3000, lambda: [p.close() for p in open_popups()])
        button.showMenu()
        QApplication.processEvents()

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
