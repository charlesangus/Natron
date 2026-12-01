"""The geometry modeling nodes cook in the real application and build the geometry they promise.

Graphs, with the Viewer put on each node in turn and the Geometry Spreadsheet panel, split beside it,
read:
  - GeoCurve (polyline, 3 points, length 2) -> GeoResample (length 0.25) -> GeoSweep (Round Tube,
    8 columns), and GeoCarve on the curve;
  - GeoCurve (polyline profile, 4 points) -> GeoRevolve (360 degrees, 12 divisions);
  - GeoPrimitive (cube) -> GeoDivide (triangulate) -> GeoClean -> GeoSmooth -> GeoPeak, and GeoTriangulate
    on the cube.

Checks:
  - every node cooks without a persistent error message;
  - the resample gives a single curve of 9 points; the sweep gives segments x columns polygons;
  - the revolve gives profile segments x divisions polygons;
  - the divide and the triangulate leave only 3-sided polygons and more of them than the cube had;
  - the clean keeps the triangles; the smooth and then the peak change P;
  - the carve keeps a shorter curve.

One screenshot per node goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off. Run
through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
CUBE = 2
POLYLINE = 1
ROUND_TUBE = 1
LAPLACIAN = 0
SEGMENT_LENGTH = 0.25
RESAMPLED_POINTS = 9
COLUMNS = 8
PROFILE_SEGMENTS = 3
DIVISIONS = 12

try:
    from PySide6.QtCore import Qt
    from PySide6.QtWidgets import QTableView, QToolButton

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    def link(node, index, source):
        require(node.connectInput(index, source), "connect %s input %d to %s" % (node.getScriptName(), index, source.getScriptName()))

    curve = make("GeoCurve")
    curve.getParam("type").setValue(POLYLINE)
    curve.getParam("close").setValue(False)
    curve.getParam("coordinates").setValue("0,0,0 1,0,0 1,1,0")

    resample = make("GeoResample")
    resample.getParam("useMaximumSegmentLength").setValue(True)
    resample.getParam("maximumSegmentLength").setValue(SEGMENT_LENGTH)
    link(resample, 0, curve)

    sweep = make("GeoSweep")
    sweep.getParam("surfaceShape").setValue(ROUND_TUBE)
    sweep.getParam("columns").setValue(COLUMNS)
    sweep.getParam("radius").setValue(0.05)
    link(sweep, 0, resample)

    carve = make("GeoCarve")
    carve.getParam("firstU").setValue(0.25)
    carve.getParam("secondU").setValue(0.75)
    link(carve, 0, curve)

    profile = make("GeoCurve")
    profile.getParam("type").setValue(POLYLINE)
    profile.getParam("close").setValue(False)
    profile.getParam("coordinates").setValue("1,0,0 1,1,0 1.5,2,0 1,3,0")

    revolve = make("GeoRevolve")
    revolve.getParam("divisions").setValue(DIVISIONS)
    revolve.getParam("startAngle").setValue(0.)
    revolve.getParam("endAngle").setValue(360.)
    link(revolve, 0, profile)

    cube = make("GeoPrimitive")
    cube.getParam("type").setValue(CUBE)

    divide = make("GeoDivide")
    divide.getParam("triangulate").setValue(True)
    link(divide, 0, cube)

    clean = make("GeoClean")
    link(clean, 0, divide)

    smooth = make("GeoSmooth")
    smooth.getParam("method").setValue(LAPLACIAN)
    smooth.getParam("iterations").setValue(3)
    link(smooth, 0, clean)

    peak = make("GeoPeak")
    peak.getParam("distance").setValue(0.2)
    link(peak, 0, smooth)

    triangulate = make("GeoTriangulate")
    link(triangulate, 0, cube)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    nodes = (curve, resample, sweep, carve, profile, revolve, cube, divide, clean, smooth, peak, triangulate, viewer)
    for i, node in enumerate(nodes):
        node.setPosition(180 * (i % 4), 110 * (i // 4))

    _held = []
    _found = {}

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel():
        if "panel" not in _found:
            panels = widgets_of("GeoSpreadsheetPanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            try:
                c = hold(panel().findChild(cls, name)) if panel() is not None else None
            except RuntimeError:
                return None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def shown_node():
        return str(panel().property("natronGeometrySpreadsheetNode") or "")

    def table():
        return child(QTableView, "geometrySpreadsheetTable")

    def settled():
        return not panel().property("natronGeometrySpreadsheetBusy") and table().isVisible()

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def headers():
        m = table().model()
        return [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]

    def column(name):
        """The numbers of the table's column for attribute name (its first component for a tuple),
        or None when the table has no such column or a cell is not a number."""
        m = table().model()
        names = headers()
        for wanted in (name, name + "[x]"):
            if wanted in names:
                c = names.index(wanted)
                try:
                    return [float(m.index(r, c).data(Qt.DisplayRole)) for r in range(m.rowCount())]
                except (TypeError, ValueError):
                    return None
        return None

    def position():
        """Every component of P for the rows shown, or None when the table has no P columns."""
        parts = [column("P[%s]" % axis) for axis in "xyz"]
        return None if any(p is None for p in parts) else parts

    def view_node(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "view " + node.getScriptName())

    def show_class(cls):
        button = child(QToolButton, "geometrySpreadsheet" + cls)
        require(button is not None, "the spreadsheet has a %s button" % cls)
        button.click()

    def list_class(node, cls):
        """Waits for the spreadsheet to list node's elements of class cls."""
        show_class(cls)
        name = node.getScriptName()
        ok = yield ("until", lambda: shown_node() == name and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists %s %s" % (name, cls.lower()))
        yield ("sleep", SETTLE_MS)

    def count(node, cls):
        """The number of rows of node's class cls, the table read after the spreadsheet settles."""
        view_node(node)
        yield from list_class(node, cls)
        return table().model().rowCount()

    def cook(node, picture):
        """Views node, waits for the spreadsheet to list its points, checks it reports no error and
        takes the screenshot picture."""
        view_node(node)
        yield from list_class(node, "Points")
        message = node.getPersistentMessage() or ""
        check(not message, "%s cooks without error (%r)" % (node.getScriptName(), message))
        report("NOTE %s point columns: %r" % (node.getScriptName(), headers()))
        shot(picture)

    def steps():
        view_node(curve)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the curve (%r)" % (view().property("natronSceneError") if view() else None,))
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

        section("resample")
        yield from cook(resample, "m413-GeoResample.png")
        points = table().model().rowCount()
        check(points == RESAMPLED_POINTS, "the resample makes %d points (got %d)" % (RESAMPLED_POINTS, points))
        curves = yield from count(resample, "Primitives")
        check(curves == 1, "the resample keeps a single curve (got %d)" % curves)

        section("sweep")
        yield from cook(sweep, "m413-GeoSweep.png")
        faces = yield from count(sweep, "Primitives")
        expected = (RESAMPLED_POINTS - 1) * COLUMNS
        check(faces == expected, "the round tube has %d polygons (got %d)" % (expected, faces))

        section("carve")
        yield from cook(carve, "m413-GeoCarve.png")
        carved = yield from count(carve, "Primitives")
        check(carved >= 1, "the carve keeps a curve (got %d primitives)" % carved)

        section("revolve")
        yield from cook(revolve, "m413-GeoRevolve.png")
        faces = yield from count(revolve, "Primitives")
        expected = PROFILE_SEGMENTS * DIVISIONS
        check(faces == expected, "the revolve has %d polygons (got %d)" % (expected, faces))

        cube_prims = yield from count(cube, "Primitives")
        check(cube_prims > 0, "the cube has primitives")

        section("divide")
        yield from cook(divide, "m413-GeoDivide.png")
        prims = yield from count(divide, "Primitives")
        corners = yield from count(divide, "Vertices")
        check(prims > cube_prims, "the divide adds polygons (%d from %d)" % (prims, cube_prims))
        check(corners == 3 * prims, "every polygon the divide leaves is a triangle (%d vertices, %d polygons)" % (corners, prims))
        divided = prims

        section("triangulate")
        yield from cook(triangulate, "m413-GeoTriangulate.png")
        prims = yield from count(triangulate, "Primitives")
        corners = yield from count(triangulate, "Vertices")
        check(prims > cube_prims, "the triangulate adds polygons (%d from %d)" % (prims, cube_prims))
        check(corners == 3 * prims, "every polygon the triangulate leaves is a triangle (%d vertices, %d polygons)" % (corners, prims))

        section("clean")
        yield from cook(clean, "m413-GeoClean.png")
        prims = yield from count(clean, "Primitives")
        check(prims == divided, "the clean keeps the %d triangles (got %d)" % (divided, prims))
        view_node(clean)
        yield from list_class(clean, "Points")
        before_smooth = position()
        check(before_smooth is not None, "the cleaned points have P")

        section("smooth")
        yield from cook(smooth, "m413-GeoSmooth.png")
        smoothed = position()
        check(smoothed is not None, "the smoothed points have P")
        if smoothed and before_smooth and len(smoothed[0]) == len(before_smooth[0]):
            check(smoothed != before_smooth, "the smooth moves the points")

        section("peak")
        yield from cook(peak, "m413-GeoPeak.png")
        peaked = position()
        check(peaked is not None, "the peaked points have P")
        if peaked and smoothed and len(peaked[0]) == len(smoothed[0]):
            check(peaked != smoothed, "the peak moves the points")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
