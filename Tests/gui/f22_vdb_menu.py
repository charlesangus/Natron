"""Checks the VDB toolbar menu, the VDB node and pipe colours, and VDBWrite's properties panel.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/f22_vdb_menu.py

Asserts:
  - the toolbox has a VDB button whose menu lists exactly the VDB nodes in VDB_IDS, none of them
    also listed under 3D or Geometry;
  - in a graph of Box -> VDBFromPolygons -> VDBSmoothSDF -> VDBWrite, Box -> GeoTransform and
    Constant -> Blur, every VDB node carries the VDB node colour preference and the non-VDB nodes
    do not;
  - the pipe leaving VDBFromPolygons is drawn in the VDB edge colour and the Box -> VDBFromPolygons
    pipe is not;
  - VDBWrite's properties panel opens.

Shots: vdb_menu.png (the open VDB menu), vdb_toolbar.png (the toolbox around the VDB button),
vdb_graph.png (the node graph fitted to its nodes), vdbwrite_panel.png (VDBWrite's panel).
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
PANEL_TIMEOUT_S = 15.0
SETTLE_MS = 500
WATCHDOG_S = 180
NODE_GAP = 200
COLUMN_GAP = 500
STRIP_HALF_WIDTH = 8
# Antialiasing blends the pipe's edges with the background; its middle keeps the pen colour.
MAX_CHANNEL_ERROR = 12
MAX_NODE_COLOUR_ERROR = 0.01

PROP_OWNED = "natronPluginOwned"
PROP_ID = "natronPluginID"
PROP_GROUPING = "natronGrouping"
PROP_TOOLBUTTON_ICON = "natronToolButtonIcon"

VDB_IDS = [
    "VDBRead", "VDBFromPolygons", "VDBFromParticles", "VDBConvert", "VDBResample",
    "VDBSmoothSDF", "VDBReshapeSDF", "VDBCombine", "VDBAnalysis", "VDBActivate", "VDBRename",
    "VDBVectorSplit", "VDBVectorMerge", "VolumeWrangle", "VolumeVisualize", "VDBWrite",
    "VolumeBlur", "VolumeSharpen",
]

try:
    import NatronEngine
    import NatronGui
    from PySide6.QtCore import QMetaObject, QPointF, QRect
    from PySide6.QtGui import QColor, QGuiApplication
    from PySide6.QtWidgets import QApplication, QGraphicsView, QLabel, QLineEdit, QMenu, QScrollArea, QToolBar

    import guitest as gt
    from guitest import check, report, require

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

    def top_menu(grouping):
        for a in NatronGui.natron.nodesMenu().actions():
            if a.property(PROP_OWNED) and a.property(PROP_GROUPING) == grouping and gt.menu_of(a) is not None:
                return gt.menu_of(a)
        return None

    def gui_widgets():
        return [w for w in gt.widgets_of("Gui") if w.isVisible()]

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        if not views:
            return None
        _held.append(views[0])
        return views[0]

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
            if grouping in (b.toolTip() or ""):
                if gt.menu_of(b).menuAction().property(PROP_GROUPING) == grouping:
                    return b
        return None

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def pref_colour(name):
        param = NatronGui.natron.getSettings().getParam(name)
        require(param is not None, "the %s preference exists" % name)
        value = param.get()
        return QColor.fromRgbF(min(max(value.r, 0.0), 1.0), min(max(value.g, 0.0), 1.0),
                               min(max(value.b, 0.0), 1.0))

    def channel_error(a, b):
        return max(abs(a.red() - b.red()), abs(a.green() - b.green()), abs(a.blue() - b.blue()))

    def node_colour_error(node, expected):
        r, g, b = node.getColor()
        return max(abs(r - expected.redF()), abs(g - expected.greenF()), abs(b - expected.blueF()))

    def pipe_middle(source, target):
        sx, sy = source.getPosition()
        sw, sh = source.getSize()
        tx, ty = target.getPosition()
        tw, _ = target.getSize()
        return QPointF((sx + sw / 2.0 + tx + tw / 2.0) / 2.0, (sy + sh + ty) / 2.0)

    def pipe_pixel(view, middle, expected):
        image = view.viewport().grab().toImage()
        centre = view.mapFromScene(middle)
        best = None
        for dy in (-4, 0, 4):
            for dx in range(-STRIP_HALF_WIDTH, STRIP_HALF_WIDTH + 1):
                x, y = centre.x() + dx, centre.y() + dy
                if not (0 <= x < image.width() and 0 <= y < image.height()):
                    continue
                pixel = image.pixelColor(x, y)
                if best is None or channel_error(pixel, expected) < channel_error(best, expected):
                    best = pixel
        return best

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

    def crop_screen(name, rect):
        QApplication.processEvents()
        screen = QGuiApplication.primaryScreen().grabWindow(0)
        rect = rect.intersected(QRect(0, 0, screen.width(), screen.height()))
        path = os.path.join(gt.OUT, name)
        if screen.copy(rect).save(path):
            report("SHOT " + path)
        else:
            report("NOTE could not save screenshot " + path)

    def close_popups():
        popup = QApplication.activePopupWidget()
        if isinstance(popup, QMenu):
            popup.close()

    def steps():
        ok = yield ("until", lambda: bool(gui_widgets()) and graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the main window and its node graph are up")
        gui = gui_widgets()[0]
        _held.append(gui)
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("VDB toolbar")
        registered = set(NatronGui.natron.getPluginIDs())
        missing = [i for i in VDB_IDS if i not in registered]
        require(not missing, "every VDB node is registered", repr(missing))

        buttons = toolbox_buttons(gui)
        report("NOTE toolbox groupings: %r" %
               [gt.menu_of(b).menuAction().property(PROP_GROUPING) for b in buttons])
        vdb_button = button_for(buttons, "VDB")
        require(vdb_button is not None, "the toolbox has a VDB button")
        check(not vdb_button.icon().isNull(), "the VDB button has an icon")
        check(vdb_button.icon().cacheKey() ==
              gt.menu_of(vdb_button).menuAction().property(PROP_TOOLBUTTON_ICON).cacheKey(),
              "the VDB button draws its grouping's toolbox icon")

        vdb_menu = gt.menu_of(vdb_button)
        listed = sorted(a.property(PROP_ID) for a in leaves_of(vdb_menu))
        check(listed == sorted(VDB_IDS),
              "the VDB menu lists exactly the VDB nodes (extra %r, missing %r)" %
              (sorted(set(listed) - set(VDB_IDS)), sorted(set(VDB_IDS) - set(listed))))
        for grouping in ("3D", "Geometry"):
            other = top_menu(grouping)
            if other is None:
                report("NOTE no %s menu to compare against" % grouping)
                continue
            leftover = sorted(set(a.property(PROP_ID) for a in leaves_of(other)) & set(VDB_IDS))
            check(not leftover, "no VDB node is still listed under %s (%r)" % (grouping, leftover))

        top_left = vdb_button.mapToGlobal(vdb_button.rect().topLeft())
        crop_screen("vdb_toolbar.png", QRect(top_left.x() - 120, top_left.y() - 120, 360, 360))

        # showMenu() would run the menu's modal loop and block this step; popup() returns at once.
        vdb_menu.popup(vdb_button.mapToGlobal(vdb_button.rect().bottomLeft()))
        yield ("sleep", SETTLE_MS)
        check(vdb_menu.isVisible(), "the VDB menu opens from its button")
        gt.shot("vdb_menu.png")
        vdb_menu.close()
        close_popups()
        yield ("sleep", SETTLE_MS)

        gt.section("VDB graph colours")
        vdb_node_colour = pref_colour("vdbNodesColor")
        vdb_edge_colour = pref_colour("VDBEdges")

        box = create("GeoPrimitive", 0, 0)
        from_polys = create("VDBFromPolygons", 0, NODE_GAP)
        smooth = create("VDBSmoothSDF", 0, 2 * NODE_GAP)
        write = create("VDBWrite", 0, 3 * NODE_GAP)
        require(from_polys.connectInput(0, box), "connect VDBFromPolygons to the Box")
        require(smooth.connectInput(0, from_polys), "connect VDBSmoothSDF to VDBFromPolygons")
        require(write.connectInput(0, smooth), "connect VDBWrite to VDBSmoothSDF")

        box2 = create("GeoPrimitive", COLUMN_GAP, 0)
        transform = create("GeoTransform", COLUMN_GAP, NODE_GAP)
        require(transform.connectInput(0, box2), "connect GeoTransform to the second Box")

        source = create("Constant", 2 * COLUMN_GAP, 0)
        blur = create("Blur", 2 * COLUMN_GAP, NODE_GAP)
        require(blur.connectInput(0, source), "connect Blur to the Constant")

        app.clearSelection()
        view = graph_view()
        QMetaObject.invokeMethod(view, "centerOnAllNodes")
        yield ("sleep", SETTLE_MS * 2)
        gt.shot("vdb_graph.png")

        for node in (from_polys, smooth, write):
            check(node_colour_error(node, vdb_node_colour) <= MAX_NODE_COLOUR_ERROR,
                  "%s carries the VDB node colour %s (got %r)" %
                  (node.getPluginID(), vdb_node_colour.name(), node.getColor()))
        for node in (box, transform, blur):
            check(node_colour_error(node, vdb_node_colour) > MAX_NODE_COLOUR_ERROR,
                  "%s does not carry the VDB node colour (got %r)" % (node.getPluginID(), node.getColor()))

        out_pixel = pipe_pixel(view, pipe_middle(from_polys, smooth), vdb_edge_colour)
        in_pixel = pipe_pixel(view, pipe_middle(box, from_polys), vdb_edge_colour)
        require(out_pixel is not None and in_pixel is not None, "the pipe middles are inside the node graph view")
        check(channel_error(out_pixel, vdb_edge_colour) <= MAX_CHANNEL_ERROR,
              "the VDBFromPolygons -> VDBSmoothSDF pipe is drawn in the VDB edge colour %s (closest pixel %s)" %
              (vdb_edge_colour.name(), out_pixel.name()))
        check(channel_error(in_pixel, vdb_edge_colour) > MAX_CHANNEL_ERROR,
              "the Box -> VDBFromPolygons pipe is not drawn in the VDB edge colour (closest pixel %s)" %
              in_pixel.name())

        gt.section("VDBWrite panel")
        app.selectNode(write, True)
        QMetaObject.invokeMethod(view, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(write) is not None, PANEL_TIMEOUT_S)
        require(ok, "VDBWrite's properties panel opens")
        yield ("sleep", SETTLE_MS * 2)
        panel = panel_of(write)
        _held.append(panel)
        for area in panel.findChildren(QScrollArea):
            content = area.widget()
            if content is not None:
                area.setMinimumHeight(content.sizeHint().height() + 4)
        yield ("sleep", SETTLE_MS)
        crop_screen("vdbwrite_panel.png", QRect(panel.mapToGlobal(panel.rect().topLeft()), panel.size()))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
