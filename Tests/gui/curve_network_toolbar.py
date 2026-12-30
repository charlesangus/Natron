"""A GUI test that inside a curve network the left toolbar and the Tab menu offer curve nodes
only: the toolbar has a Generators, a Filters, a Timing, a Combine and a Kernels button, each with an
icon of its own rather than the target's colour swatch and listing its curve nodes with an icon, and one button for Backdrop and Dot, without Input;
no button is a Viewers one and none lists the Curve Viewer the network makes for itself; the Tab menu lists
the same node types and no shader, image or kernel_* node, nor the Curve Viewer, and the Curve Kernel's old names typed
in it find the Curve Kernel under its own label with no entry of their own; and the main graph's toolbar has its
groupings again. A node created with one node selected lands right of it on its row inside the
network, a node spliced in after it pushes the downstream node further right, and in the main graph
it lands below the selected node. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \\
        NATRON_GUI_TEST_OUT=build/m486-gui/toolbar GUI_TEST_TIMEOUT=300 \\
        Tests/gui/run-gui-test.sh Tests/gui/curve_network_toolbar.py <AppImage or build/fast/App/Natron>'

Shots: curve_network_toolbar.png (the network's graph) and curve_network_toolbar_main.png (the
main graph).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
WATCHDOG_S = 280
SETTLE_MS = 500
CATEGORIES = {
    "Generators": ("curve_Constant", "curve_Wave", "curve_Noise", "curve_Fetch", "curve_ImageSample",
                   "curve_Shape", "curve_Track", "curve_Camera", "curve_Geometry", "curve_Keyed"),
    "Filters": ("curve_Limit", "curve_Slope", "curve_Area", "curve_Filter", "curve_Lag", "curve_Spring"),
    "Timing": ("curve_Shift", "curve_Trim", "curve_Cycle", "curve_Stretch", "curve_Resample"),
    "Combine": ("curve_Rename", "curve_Delete", "curve_Switch", "curve_Merge", "curve_Math", "curve_Blend",
                "curve_LayerMix", "curve_Project"),
    "Kernels": ("curve_Kernel", "curve_Expression", "curve_KernelGraph"),
    "Export": ("curve_Export",),
}
UNLISTED = ("curve_Output", "curve_Viewer")
CURVE_NODES = tuple(pid for ids in CATEGORIES.values() for pid in ids)
BUTTON_COUNT = len(CATEGORIES) + 1
UTILITIES = ("Backdrop", "Dot")
CURVE_KERNEL = "curve_Kernel"
CURVE_KERNEL_LABEL = "Curve Kernel"
CURVE_KERNEL_OLD_NAMES = ("curvewrangle", "wrangle")
PROP_ID = "natronPluginID"
PROP_OWNED = "natronPluginOwned"
PROP_GROUPING = "natronGrouping"
PROP_ALIASES = "natronSearchAliases"
ICON_PX = 24
# The colour swatch a category without an icon falls back to fills nearly the whole square; a
# stroked line icon covers well under half of it.
MAX_ICON_COVERAGE = 0.6

try:
    import faulthandler

    import NatronEngine
    import NatronGui
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import check, report, require

    import shader_graph_util as sg
    import tabtabtab_natron

    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    def menu_actions(menu, found):
        """Every plug-in action under menu, recursively."""
        for a in menu.actions():
            sub = gt.menu_of(a)
            if sub is not None:
                menu_actions(sub, found)
                continue
            value = a.property(PROP_ID)
            if isinstance(value, str) and value:
                found.append(a)
        return found

    def main_groupings():
        found = []
        for a in NatronGui.natron.nodesMenu().actions():
            if a.property(PROP_OWNED) and gt.menu_of(a) is not None:
                found.append(a.property(PROP_GROUPING))
        return found

    def button_groupings():
        return [gt.menu_of(b).menuAction().property(PROP_GROUPING) for b in sg.toolbox_buttons()]

    def icon_image(icon):
        return icon.pixmap(ICON_PX, ICON_PX).toImage()

    def coverage(image):
        """The fraction of image's pixels that are not fully transparent."""
        total = image.width() * image.height()
        if total == 0:
            return 1.0
        drawn = 0
        for y in range(image.height()):
            for x in range(image.width()):
                if image.pixelColor(x, y).alpha() > 0:
                    drawn += 1
        return float(drawn) / total

    def check_category_icons(label, category_buttons):
        images = []
        for button in category_buttons:
            category = gt.menu_of(button).menuAction().property(PROP_GROUPING)
            image = icon_image(button.icon())
            covered = coverage(image)
            check(covered < MAX_ICON_COVERAGE, "%s: the %s button draws a line icon, not a colour swatch (%.2f covered)"
                  % (label, category, covered))
            for other_category, other in images:
                check(image != other, "%s: the %s and %s buttons draw different icons" % (label, category, other_category))
            images.append((category, image))

    def check_network_toolbox(label):
        buttons = sg.toolbox_buttons()
        report("NOTE %s: %d buttons, groupings %r" % (label, len(buttons), button_groupings()))
        check(len(buttons) == BUTTON_COUNT, "%s has a button per category %r and one for Backdrop and Dot (%d buttons)"
              % (label, sorted(CATEGORIES), len(buttons)))
        for button in buttons:
            check(not button.icon().isNull(), "%s: the button %r draws an icon" % (label, button.text()))
        category_buttons = []
        for category, expected in CATEGORIES.items():
            found = [b for b in buttons if gt.menu_of(b).menuAction().property(PROP_GROUPING) == category]
            check(len(found) == 1, "%s has one %s button (%d)" % (label, category, len(found)))
            if len(found) != 1:
                continue
            category_buttons.append(found[0])
            actions = menu_actions(gt.menu_of(found[0]), [])
            ids = [a.property(PROP_ID) for a in actions]
            check(sorted(ids) == sorted(expected), "%s: %s lists %r (%r)" % (label, category, sorted(expected), sorted(ids)))
            for a in actions:
                check(not a.icon().isNull(), "%s: %s has a menu icon" % (label, a.property(PROP_ID)))
        check_category_icons(label, category_buttons)
        others = [b for b in buttons if not any(b is c for c in category_buttons)]
        utility_ids = sorted(a.property(PROP_ID) for b in others for a in menu_actions(gt.menu_of(b), []))
        check(utility_ids == sorted(UTILITIES), "%s offers Backdrop and Dot, and no Input (%r)" % (label, utility_ids))
        groupings = button_groupings()
        check("Viewers" not in groupings, "%s has no Viewers button (%r)" % (label, groupings))
        every_id = [a.property(PROP_ID) for b in buttons for a in menu_actions(gt.menu_of(b), [])]
        offered = sorted(pid for pid in UNLISTED if pid in every_id)
        check(not offered, "%s offers neither the Output nor the Curve Viewer (%r)" % (label, offered))

    def create_after_selected(plugin_id, selected, group=None):
        """Creates plugin_id auto-connected to selected, the one selected node, as the toolbar and
        the Tab menu do."""
        app.selectNode(selected, True)
        QApplication.processEvents()
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False),
                 "CreateNodeArgsPropAutoConnect": NatronEngine.BoolNodeCreationProperty(True)}
        node = app.createNode(plugin_id, -1, group, props)
        require(node is not None, "created a %s after the selected %s" % (plugin_id, selected.getScriptName()))
        QApplication.processEvents()
        return node

    def reads(node, source):
        for i in range(node.getMaxInputCount()):
            fed = node.getInput(i)
            if fed is not None and fed.getScriptName() == source.getScriptName():
                return True
        return False

    def rect_of(node):
        x, y = node.getPosition()[0:2]
        w, h = node.getSize()[0:2]
        return x, y, w, h

    def check_network_placement(network, graph):
        gt.section("placement in the network")
        ok = yield from sg.focus_graph(graph)
        require(ok, "the network's graph is focused in an active window")
        wave = sg.create(app, "curve_Wave", -900, 600, network)
        limit = create_after_selected("curve_Limit", wave, network)
        check(reads(limit, wave), "the Limit reads the selected Wave")
        wx, wy, ww, wh = rect_of(wave)
        lx, ly, _lw, _lh = rect_of(limit)
        check(lx > wx + ww, "a Limit created with the Wave selected lands right of it (Wave %r, Limit %r)"
              % ((wx, wy, ww), (lx, ly)))
        check(abs(ly - wy) <= wh / 2.0, "the Limit is on the Wave's row (Wave y %r, Limit y %r)" % (wy, ly))

        slope = create_after_selected("curve_Slope", wave, network)
        check(reads(slope, wave) and reads(limit, slope), "the Slope is spliced between the Wave and the Limit")
        sx, sy, sw, _sh = rect_of(slope)
        lx, ly, _lw, _lh = rect_of(limit)
        check(wx + ww < sx and sx + sw < lx,
              "the Slope lands right of the Wave and pushes the Limit right (Wave %r, Slope %r, Limit %r)"
              % ((wx, ww), (sx, sw), lx))
        check(abs(sy - wy) <= wh / 2.0 and abs(ly - wy) <= wh / 2.0,
              "the three nodes share the Wave's row (y %r, %r, %r)" % (wy, sy, ly))

    def check_main_placement(main_graph):
        gt.section("placement in the main graph")
        ok = yield from sg.focus_graph(main_graph)
        require(ok, "the main graph is focused in an active window")
        first = sg.create(app, "Blur", -900, 600)
        second = create_after_selected("Blur", first)
        fx, fy, fw, fh = rect_of(first)
        sx, sy, sw, _sh = rect_of(second)
        check(sy > fy + fh, "in the main graph a Blur created with a Blur selected lands below it (%r, %r)"
              % ((fx, fy, fh), (sx, sy)))
        check(abs((sx + sw / 2.0) - (fx + fw / 2.0)) <= fw / 2.0,
              "the new Blur is centred under the selected one (x %r, %r)" % (fx, sx))

    def check_old_kernel_names(line_edit, list_view):
        """Each old name typed in the open Tab menu finds the Curve Kernel under its own label, once,
        and no row is named after the old name."""
        items = [i for i in tabtabtab_natron._plugin.get_items()
                 if i["menuobj"].property(PROP_ID) == CURVE_KERNEL]
        check(len(items) == 1, "the Tab menu has one %s item (%d)" % (CURVE_KERNEL, len(items)))
        aliases = str(items[0]["menuobj"].property(PROP_ALIASES) or "").split(",") if items else []
        for typed in CURVE_KERNEL_OLD_NAMES:
            check(typed in aliases, "%s's search aliases hold %s (%r)" % (CURVE_KERNEL, typed, aliases))
            check(typed not in set(i.lower() for i in NatronGui.natron.getPluginIDs()),
                  "no plug-in is registered as %s" % typed)
            line_edit.setText(typed)
            yield ("sleep", SETTLE_MS)
            model = list_view.model()
            entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
            rows = [e.split("[")[0].strip() for e in entries]
            check(rows[:1] == [CURVE_KERNEL_LABEL], "'%s' lists %s first (got %r)" % (typed, CURVE_KERNEL_LABEL, entries))
            check(rows.count(CURVE_KERNEL_LABEL) == 1, "'%s' lists %s once (got %r)" % (typed, CURVE_KERNEL_LABEL, entries))
            check(not any(r.lower() == typed for r in rows),
                  "'%s' lists no entry named after the old name (got %r)" % (typed, entries))
        line_edit.setText("")
        yield ("sleep", SETTLE_MS)

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("main graph at startup")
        expected = len(main_groupings())
        ok = yield ("until", sg.toolbox_settled(lambda n: n == expected), 20.0)
        check(ok, "the startup toolbar settles on %d buttons (%d)" % (expected, len(sg.toolbox_buttons())))

        gt.section("curve network graph")
        network = sg.create(app, "CurveNetwork", 0, 0)
        yield ("sleep", SETTLE_MS)
        require(sg.open_graph(app, network), "the network's graph has a tab")
        ok = yield ("until", lambda: sg.graph_of(network) is not None and sg.graph_of(network).isVisible(), 10.0)
        require(ok, "the network's graph is shown")
        yield ("sleep", SETTLE_MS)
        graph = sg.graph_of(network)
        ok = yield ("until", sg.toolbox_settled(lambda n: n == BUTTON_COUNT), 20.0)
        check(ok, "the network's toolbar settles on %d buttons (%d)" % (BUTTON_COUNT, len(sg.toolbox_buttons())))
        check_network_toolbox("the network's toolbar")
        main = set(g for g in main_groupings() if g)
        leaked = sorted(g for g in button_groupings() if g in main)
        check(not leaked, "the network's toolbar has none of the main graph's groupings (got %r)" % leaked)
        gt.shot("curve_network_toolbar.png")

        gt.section("tab menu")
        popup, line_edit, list_view = yield from sg.open_tab_menu(graph)
        require(popup is not None, "Tab opens the menu in the network's graph")
        context = tabtabtab_natron._plugin.context() or {}
        check(tabtabtab_natron._network_target(context) == "curve", "the Tab menu's target is curve")
        ids = [i for i in sg.listed_plugin_ids(tabtabtab_natron) if i]
        report("NOTE the Tab menu lists %r" % sorted(ids))
        check(sorted(ids) == sorted(CURVE_NODES + UTILITIES),
              "the Tab menu lists the curve nodes, Backdrop and Dot only (%r)" % sorted(ids))
        check("Input" not in ids, "the Tab menu does not list Input")
        check("curve_Viewer" not in ids, "the Tab menu does not list the Curve Viewer")
        yield from check_old_kernel_names(line_edit, list_view)
        line_edit = None
        list_view = None
        sg.close_tab_menu(popup)
        yield from check_network_placement(network, sg.graph_of(network))

        gt.section("back on the main graph")
        main_graph = sg.show_root_graph(app)
        require(main_graph is not None, "the main graph is shown")
        yield ("until", sg.toolbox_settled(lambda n: n == expected), 20.0)
        check(button_groupings() == main_groupings(),
              "the main graph's toolbar has one button per nodes-menu grouping again (%r)" % button_groupings())
        gt.shot("curve_network_toolbar_main.png")
        yield from check_main_placement(main_graph)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
