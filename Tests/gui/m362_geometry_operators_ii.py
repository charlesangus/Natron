"""GeoPolyExtrude, GeoBoolean, GeoFuse, GeoAttribCreate, GeoAttribPromote and GeoToUSD in one chain.

Graph: GeoPrimitive (cube) -> GeoPolyExtrude (primitive 0, distance 0.5) -> GeoBoolean (A; B is a
GeoPrimitive sphere, Subtract A minus B) -> GeoFuse -> GeoAttribCreate (a point float "weight")
-> GeoAttribCreate (a primitive dictionary "meta" holding {"k": 1}) -> GeoAttribPromote (weight,
point to primitive) -> GeoToUSD, with the Viewer on each node in turn.
Checks:
  - every node cooks without a persistent message;
  - the extrude lists more primitives than the cube, the Boolean a different point count or
    different bounds from the extrude;
  - the dictionary shows in the Geometry Spreadsheet as JSON text holding the key and its value;
  - the promoted attribute is a primitive column and no longer a point column;
  - raising the Number of Attributes of a GeoAttribCreate to 3 adds the numbered knob blocks, and
    lowering it to 1 removes them;
  - the GeoToUSD output is drawn by the viewer.

One screenshot per node goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SPREADSHEET = "geometrySpreadsheet"
CLASS_POINT = 0
CLASS_PRIMITIVE = 2
TYPE_FLOAT = 0
TYPE_DICTIONARY = 7
SHAPE_CUBE = 2
SHAPE_SPHERE = 3
BALL_RADIUS = 0.6
OPERATION_SUBTRACT = 2
SUBTRACT_A_MINUS_B = 0
EXTRUDE_DISTANCE = 0.5
WEIGHT = 0.5
DICT_TEXT = '{"k": 1}'

try:
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QLabel, QTableView, QToolButton, QWidget

    import NatronEngine

    from guitest import check, finish, node_error, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    cube = make("GeoPrimitive")
    cube.getParam("type").setValue(SHAPE_CUBE)

    extrude = make("GeoPolyExtrude")
    extrude.getParam("group").setValue("0")
    extrude.getParam("distance").setValue(EXTRUDE_DISTANCE)
    require(extrude.connectInput(0, cube), "connect the GeoPolyExtrude to the cube")

    ball = make("GeoPrimitive")
    ball.getParam("type").setValue(SHAPE_SPHERE)
    ball.getParam("sphereRadius").setValue(BALL_RADIUS)

    boolean = make("GeoBoolean")
    boolean.getParam("operation").setValue(OPERATION_SUBTRACT)
    boolean.getParam("subtract").setValue(SUBTRACT_A_MINUS_B)
    require(boolean.connectInput(0, extrude), "connect the GeoBoolean A to the GeoPolyExtrude")
    require(boolean.connectInput(1, ball), "connect the GeoBoolean B to the sphere")

    fuse = make("GeoFuse")
    require(fuse.connectInput(0, boolean), "connect the GeoFuse to the GeoBoolean")

    weights = make("GeoAttribCreate")
    weights.getParam("attribute1Name").setValue("weight")
    weights.getParam("attribute1Class").setValue(CLASS_POINT)
    weights.getParam("attribute1Type").setValue(TYPE_FLOAT)
    weights.getParam("attribute1WriteValues").setValue(True)
    weights.getParam("attribute1Value").setValue(WEIGHT)
    require(weights.connectInput(0, fuse), "connect the point GeoAttribCreate to the GeoFuse")

    dictionary = make("GeoAttribCreate")
    dictionary.getParam("attribute1Name").setValue("meta")
    dictionary.getParam("attribute1Class").setValue(CLASS_PRIMITIVE)
    dictionary.getParam("attribute1Type").setValue(TYPE_DICTIONARY)
    dictionary.getParam("attribute1WriteValues").setValue(True)
    dictionary.getParam("attribute1Dictionary").setValue(DICT_TEXT)
    require(dictionary.connectInput(0, weights), "connect the dictionary GeoAttribCreate to the point one")

    promote = make("GeoAttribPromote")
    promote.getParam("originalName").setValue("weight")
    promote.getParam("originalClass").setValue(CLASS_POINT)
    promote.getParam("newClass").setValue(CLASS_PRIMITIVE)
    require(promote.connectInput(0, dictionary), "connect the GeoAttribPromote to the dictionary GeoAttribCreate")

    to_usd = make("GeoToUSD")
    require(to_usd.connectInput(0, promote), "connect the GeoToUSD to the GeoAttribPromote")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    chain = (cube, extrude, boolean, fuse, weights, dictionary, promote, to_usd, viewer)
    for i, node in enumerate(chain):
        node.setPosition(200 * (i % 3), 120 * (i // 3))
    ball.setPosition(400, 120)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = widgets_of("GeoSpreadsheetPanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            try:
                c = hold(p.findChild(cls, name)) if p is not None else None
            except RuntimeError:
                return None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def shown_node():
        return str(panel().property("natronGeometrySpreadsheetNode") or "")

    def panel_state(name):
        return panel().property("natronGeometrySpreadsheet" + name)

    def sheet_state(name):
        return child(QWidget, SPREADSHEET).property("natronGeoSpreadsheet" + name)

    def table():
        return child(QTableView, SPREADSHEET + "Table")

    def message():
        return child(QLabel, SPREADSHEET + "Message")

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def class_count(label):
        button = child(QToolButton, SPREADSHEET + label)
        try:
            return int(button.text().split()[-1])
        except (AttributeError, ValueError, IndexError):
            return None

    def show_class(label):
        child(QToolButton, SPREADSHEET + label).click()
        return sheet_state("Class") == label

    def settled():
        return panel() is not None and not panel_state("Busy") and table() is not None and table().isVisible()

    def headers():
        m = table().model()
        return [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]

    def column_cells(name):
        m = table().model()
        names = headers()
        if name not in names:
            return None
        c = names.index(name)
        return ["" if m.index(r, c).data() is None else str(m.index(r, c).data()) for r in range(m.rowCount())]

    def extent():
        """The (min, max) of every P component over the shown points, or None."""
        bounds = []
        for axis in "xyz":
            cells = column_cells("P[%s]" % axis)
            if not cells:
                return None
            values = [float(x) for x in cells]
            bounds.append((round(min(values), 4), round(max(values), 4)))
        return tuple(bounds)

    def view_node(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "view " + node.getScriptName())

    def cooked(node, plugin, shot_name):
        """Views node, waits for the spreadsheet to list its geometry, and checks it cooked cleanly."""
        section(plugin)
        view_node(node)
        child(QToolButton, SPREADSHEET + "Points").click()
        name = node.getScriptName()
        ok = yield ("until", lambda: shown_node() == name and settled() and class_count("Points") is not None, POLL_TIMEOUT_S)
        check(ok, "the %s output is listed (message %r)" % (plugin, message().text() if message() else None))
        check(node_error(node) == "", "the %s cooks without an error (got %r)" % (plugin, node_error(node)))
        shot(shot_name)

    def steps():
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        view_node(cube)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the cube (%r)" % (view().property("natronSceneError") if view() else None,))
        require(panel() is not None, "the Geometry Spreadsheet panel exists")

        home = view()
        while home is not None and home.metaObject().className().split("::")[-1] != "TabWidget":
            home = home.parentWidget()
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("geometrySpreadsheet", split), "move the Geometry Spreadsheet panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the panel shows")
        require(table() is not None, "the panel has its table")
        app.getViewer(viewer.getScriptName()).seek(1)

        yield from cooked(cube, "GeoPrimitive", "m362-GeoPrimitive.png")
        cube_prims = class_count("Primitives")
        report("NOTE cube primitives %r" % (cube_prims,))

        yield from cooked(extrude, "GeoPolyExtrude", "m362-GeoPolyExtrude.png")
        extruded_prims = class_count("Primitives")
        check(cube_prims is not None and extruded_prims is not None and extruded_prims > cube_prims,
              "the extrude adds primitives (%r after, %r before)" % (extruded_prims, cube_prims))
        check(show_class("Points"), "the Points class is shown")
        extruded_points = class_count("Points")
        extruded_extent = extent()

        yield from cooked(boolean, "GeoBoolean", "m362-GeoBoolean.png")
        check(show_class("Points"), "the Points class is shown")
        cut_points = class_count("Points")
        cut_extent = extent()
        report("NOTE extrude %r points %r, boolean %r points %r" % (extruded_extent, extruded_points, cut_extent, cut_points))
        check(cut_points != extruded_points or cut_extent != extruded_extent,
              "the Boolean changes the point count or the bounds")

        yield from cooked(fuse, "GeoFuse", "m362-GeoFuse.png")

        yield from cooked(weights, "GeoAttribCreate (point)", "m362-GeoAttribCreate-point.png")
        check(show_class("Points"), "the Points class is shown")
        check("weight" in headers(), "the point attribute weight is a column (got %r)" % (headers(),))
        point_weights = column_cells("weight")
        check(point_weights is not None and len(point_weights) > 0
              and all(abs(float(x) - WEIGHT) < 1e-4 for x in point_weights),
              "each point weight is %g (got %r)" % (WEIGHT, (point_weights or [])[:4]))

        yield from cooked(dictionary, "GeoAttribCreate (dictionary)", "m362-GeoAttribCreate.png")
        check(show_class("Primitives"), "the Primitives class is shown")
        names = headers()
        check("meta" in names, "the dictionary attribute meta is a primitive column (got %r)" % (names,))
        cells = column_cells("meta") or []
        report("NOTE meta cells: %r" % (cells[:2],))
        check(bool(cells) and all('"k"' in c and "1" in c for c in cells),
              "each meta cell shows the dictionary as JSON text (got %r)" % (cells[:2],))

        section("GeoAttribCreate count")
        count = dictionary.getParam("numberOfAttributes")
        check(count is not None, "GeoAttribCreate has a numberOfAttributes knob")
        check(dictionary.getParam("attribute2Name") is None, "no second block with one attribute")
        count.setValue(3)
        ok = yield ("until", lambda: dictionary.getParam("attribute3Name") is not None, POLL_TIMEOUT_S)
        check(ok, "a count of 3 adds the third block's name knob")
        check(dictionary.getParam("attribute2Name") is not None, "a count of 3 adds the second block's name knob")
        check(dictionary.getParam("attribute3Type") is not None, "a count of 3 adds the third block's type knob")
        count.setValue(1)
        ok = yield ("until", lambda: dictionary.getParam("attribute3Name") is None, POLL_TIMEOUT_S)
        check(ok, "a count of 1 removes the third block's name knob")
        check(dictionary.getParam("attribute2Name") is None, "a count of 1 removes the second block's name knob")
        check(dictionary.getParam("attribute1Name") is not None, "the first block stays")
        check(dictionary.getParam("attribute1Dictionary").getValue() == DICT_TEXT, "the first block keeps its dictionary text")

        yield from cooked(promote, "GeoAttribPromote", "m362-GeoAttribPromote.png")
        check(show_class("Primitives"), "the Primitives class is shown")
        promoted = column_cells("weight")
        check(promoted is not None and len(promoted) > 0, "weight is a primitive column after the promote")
        check(promoted is not None and all(abs(float(x) - WEIGHT) < 1e-4 for x in promoted),
              "each promoted weight is %g (got %r)" % (WEIGHT, (promoted or [])[:4]))
        check(show_class("Points"), "the Points class is shown")
        check("weight" not in headers(), "weight is no longer a point column")

        section("GeoToUSD")
        view_node(to_usd)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the viewer draws the GeoToUSD output")
        check(node_error(to_usd) == "", "the GeoToUSD cooks without an error (got %r)" % (node_error(to_usd),))
        info = to_usd.getPersistentMessage() or ""
        info_type = to_usd.getPersistentMessageType()
        check(info.startswith("Prims written") and info_type == NatronEngine.Natron.MessageTypeEnum.eMessageTypeInfo,
              "the GeoToUSD reports what it wrote as an info message (%r, %r)" % (info, info_type))
        shot("m362-GeoToUSD.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
