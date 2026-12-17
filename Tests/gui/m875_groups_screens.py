"""Group columns in the geometry spreadsheet and a material assigned to a group's subset.

Graph: GeoPrimitive (cube, one division per side: 6 primitives, the +Y one is number 2) -> GeoGroup
"top" (primitive 2) -> GeoGroup "sides" (primitives 0 1 4 5) -> GeoToUSD (Path Prefix /geo) ->
USDAssignMaterial (Prim Pattern /geo/mesh_0/top, a red USDPreviewSurface on its Material input) ->
Viewer1.
Checks:
  - with the viewer on the second GeoGroup, the Geometry Spreadsheet's Primitives class has
    group:top and group:sides columns, the top face reads 1 under group:top and 0 under group:sides,
    a side face the reverse;
  - with the viewer on the USDAssignMaterial, the top view shows red at the centre of the top face
    and the front view shows no red on a side face.

Screenshots to $NATRON_GUI_TEST_OUT: m875-spreadsheet-groups.png, m875-subset-material.png.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import faulthandler
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
WATCHDOG_S = 280
MESH_PATH = "/geo/mesh_0"
TOP_PRIM = 2
SIDE_PRIM = 0
PRIMITIVES = 6

try:
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QTableView, QToolButton, QWidget

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=open(os.path.join(OUT, "watchdog.txt"), "w"))

    def make(plugin, x, y):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", 0, 0)
    cube.getParam("type").setValue(2)
    cube.getParam("cubeSubdivisions").set(1, 1, 1)

    def make_group(name, pattern, y):
        node = make("GeoGroup", 0, y)
        node.getParam("groupName").setValue(name)
        node.getParam("groupType").setValue(1)
        node.getParam("usePattern").setValue(True)
        node.getParam("pattern").setValue(pattern)
        return node

    top_group = make_group("top", str(TOP_PRIM), 100)
    sides_group = make_group("sides", "0 1 4 5", 200)
    require(top_group.connectInput(0, cube), "connect the top GeoGroup to the GeoPrimitive")
    require(sides_group.connectInput(0, top_group), "connect the sides GeoGroup to the top GeoGroup")

    to_usd = make("GeoToUSD", 0, 300)
    # The Path Prefix default follows the node name; pin it so MESH_PATH is stable.
    to_usd.getParam("pathPrefix").setValue("/geo")
    require(to_usd.connectInput(0, sides_group), "connect the GeoToUSD to the sides GeoGroup")

    red = make("USDPreviewSurface", 250, 300)
    red.getParam("primPath").setValue("/Red")
    red.getParam("diffuseColor").set(0.8, 0.1, 0.1, 1.0)
    assign = make("USDAssignMaterial", 0, 400)
    assign.getParam("primPattern").setValue(MESH_PATH + "/top")
    require(assign.connectInput(0, to_usd), "connect the USDAssignMaterial to the GeoToUSD")
    require(assign.connectInput(1, red), "connect the USDPreviewSurface to the Material input")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 500)

    # Kept for the whole run: a child wrapper dies with a temporary parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def panel():
        panels = widgets_of("GeoSpreadsheetPanel")
        return hold(panels[0]) if panels else None

    def child(cls, name):
        p = panel()
        try:
            return hold(p.findChild(cls, name)) if p is not None else None
        except RuntimeError:
            return None

    def table():
        return child(QTableView, "geometrySpreadsheetTable")

    def headers():
        m = table().model()
        return [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]

    def cell(row, name):
        m = table().model()
        return str(m.index(row, headers().index(name)).data(Qt.DisplayRole))

    def settled():
        p = panel()
        return p is not None and not p.property("natronGeometrySpreadsheetBusy") and table() is not None and table().isVisible()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def view_node(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "view " + node.getScriptName())

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    # The scene view is not a ViewerGL, so the shared viewer sampler finds nothing in 3D; a screen grab
    # reads the scene view's centre, since a widget grab of GL can come out blank under llvmpipe.
    def view_colour_at(point):
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        at = v.mapToGlobal(point)
        c = QGuiApplication.primaryScreen().grabWindow(0).toImage().pixelColor(at.x(), at.y())
        return (c.red(), c.green(), c.blue())

    def view_centre_colour():
        v = view()
        return None if v is None else view_colour_at(v.rect().center())

    def view_background_colour():
        v = view()
        return None if v is None else view_colour_at(v.rect().topLeft() + QPoint(8, 8))

    # An undrawn view or a blank grab is also not red, so a side face must differ from the background too.
    def is_drawn_and_not_red():
        c = view_centre_colour()
        bg = view_background_colour()
        if c is None or bg is None or is_red(c):
            return False
        return sum(abs(a - b) for a, b in zip(c, bg)) > 30

    def is_red(c):
        return c is not None and c[0] > 40 and c[0] > 2 * c[1] and c[0] > 2 * c[2]

    def spreadsheet_section():
        section("spreadsheet")
        view_node(sides_group)
        sheet = child(QWidget, "geometrySpreadsheet")
        require(sheet is not None, "the panel has its sheet")
        button = child(QToolButton, "geometrySpreadsheetPrimitives")
        require(button is not None, "the panel has its Primitives class button")
        ok = yield ("until", settled, POLL_TIMEOUT_S)
        require(ok, "the panel settles on the grouped cube")

        # Syncing with the viewer can switch the class back after a click, so the click repeats until it holds.
        def primitives_shown():
            if sheet.property("natronGeoSpreadsheetClass") != "Primitives":
                button.click()
                return False
            return (settled() and int(sheet.property("natronGeoSpreadsheetRows") or 0) == PRIMITIVES
                    and "group:top" in headers())

        ok = yield ("until", primitives_shown, POLL_TIMEOUT_S)
        names = headers()
        report("NOTE primitive columns: %r" % (names,))
        check(ok, "the Primitives class lists the cube's %d faces with group columns (got %r)" % (PRIMITIVES, names))
        check("group:top" in names and "group:sides" in names, "the headers include group:top and group:sides (got %r)" % (names,))
        if "group:top" in names and "group:sides" in names:
            check(cell(TOP_PRIM, "group:top") == "1", "the top face reads 1 under group:top (got %r)" % cell(TOP_PRIM, "group:top"))
            check(cell(TOP_PRIM, "group:sides") == "0", "the top face reads 0 under group:sides (got %r)" % cell(TOP_PRIM, "group:sides"))
            check(cell(SIDE_PRIM, "group:top") == "0", "a side face reads 0 under group:top (got %r)" % cell(SIDE_PRIM, "group:top"))
            check(cell(SIDE_PRIM, "group:sides") == "1", "a side face reads 1 under group:sides (got %r)" % cell(SIDE_PRIM, "group:sides"))
        shot("m875-spreadsheet-groups.png")

    def material_section():
        section("subset material")
        view_node(assign)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view draws the assigned scene (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_A)
        yield ("sleep", SETTLE_MS)
        shot("m875-subset-material.png")

        key(Qt.Key_C)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        require(ok, "the view switches to the top view")
        key(Qt.Key_A)
        ok = yield ("until", lambda: is_red(view_centre_colour()), POLL_TIMEOUT_S)
        check(ok, "the top face is red-dominant under the material on the top subset (got %r)" % (view_centre_colour(),))

        key(Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", POLL_TIMEOUT_S)
        require(ok, "the view switches to the front view")
        key(Qt.Key_A)
        ok = yield ("until", is_drawn_and_not_red, POLL_TIMEOUT_S)
        check(ok, "a side face is drawn and not red-dominant (got %r, background %r)"
              % (view_centre_colour(), view_background_colour()))

    def steps():
        view_node(sides_group)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the grouped cube")
        require(panel() is not None, "the Geometry Spreadsheet panel exists")
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("geometrySpreadsheet", split), "move the Geometry Spreadsheet panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the panel shows")
        yield from spreadsheet_section()
        yield from material_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
