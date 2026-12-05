"""GeoPolyBevel, GeoPolyReduce and GeoRemesh cook in the real application and change the mesh as promised.

Graph: GeoPrimitive (cube, one face per side) -> GeoPolyBevel (every edge, offset 0.1, 1 division) = bevel;
GeoPrimitive (sphere) -> GeoPolyReduce (25% of the polygons) = reduce; the same sphere -> GeoRemesh
(uniform target edge length in scene units) = remesh. The Viewer is put on each node in turn and the
Geometry Spreadsheet panel, split beside it, is read.

Checks:
  - every node cooks without a persistent error message;
  - the bevelled cube has 26 primitives (6 faces, 12 edge strips, 8 corners);
  - the reduce keeps about a quarter of the sphere's primitives (within 10% of the input count);
  - the remesh output is only triangles (vertices = 3 x primitives) and its primitive count differs
    from the input's.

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
SPHERE = 3
SPHERE_SEGMENTS = 24
BEVEL_OFFSET = 0.1
BEVEL_PRIMITIVES = 26
REDUCE_PERCENT = 25.
REDUCE_TOLERANCE = 0.10
REMESH_EDGE_LENGTH = 0.25

try:
    from PySide6.QtWidgets import QToolButton

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    def link(node, index, source):
        require(node.connectInput(index, source), "connect %s input %d to %s" % (node.getScriptName(), index, source.getScriptName()))

    cube = make("GeoPrimitive")
    cube.getParam("type").setValue(CUBE)
    cube.getParam("cubeSubdivisions").set(1, 1, 1)

    bevel = make("GeoPolyBevel")
    bevel.getParam("groupType").setValue(0)
    bevel.getParam("offset").setValue(BEVEL_OFFSET)
    bevel.getParam("divisions").setValue(1)
    link(bevel, 0, cube)

    sphere = make("GeoPrimitive")
    sphere.getParam("type").setValue(SPHERE)
    sphere.getParam("sphereRows").setValue(SPHERE_SEGMENTS)
    sphere.getParam("sphereColumns").setValue(SPHERE_SEGMENTS)

    reduce_node = make("GeoPolyReduce")
    reduce_node.getParam("target").setValue(0)
    reduce_node.getParam("percentage").setValue(REDUCE_PERCENT)
    link(reduce_node, 0, sphere)

    remesh = make("GeoRemesh")
    remesh.getParam("edgeLengths").setValue(0)
    remesh.getParam("sizeRelativeToMean").setValue(False)
    remesh.getParam("targetSize").setValue(REMESH_EDGE_LENGTH)
    link(remesh, 0, sphere)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((cube, bevel, sphere, reduce_node, remesh, viewer)):
        node.setPosition(180 * (i % 3), 110 * (i // 3))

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
        from PySide6.QtWidgets import QTableView
        return child(QTableView, "geometrySpreadsheetTable")

    def settled():
        return not panel().property("natronGeometrySpreadsheetBusy") and table().isVisible()

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def view_node(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "view " + node.getScriptName())

    def show_class(cls):
        button = child(QToolButton, "geometrySpreadsheet" + cls)
        require(button is not None, "the spreadsheet has a %s button" % cls)
        button.click()

    def count(node, cls):
        """Views node, waits for the spreadsheet to list its elements of class cls and returns their
        number; the class is switched after the node is shown so a stale table cannot satisfy the wait."""
        view_node(node)
        name = node.getScriptName()
        ok = yield ("until", lambda: shown_node() == name and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists %s" % name)
        show_class(cls)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: shown_node() == name and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists the %s of %s" % (cls.lower(), name))
        return table().model().rowCount()

    def cook(node, picture):
        """Counts node's primitives and vertices, checks it reports no error and takes the screenshot picture."""
        primitives = yield from count(node, "Primitives")
        vertices = yield from count(node, "Vertices")
        message = node.getPersistentMessage() or ""
        # Python sees only the message text, not its severity, so the one informational message a
        # successful cook leaves (GeoRemesh's summary) is recognised by its wording.
        check(not message or message.startswith("Remeshed "), "%s cooks without error (%r)" % (node.getScriptName(), message))
        report("NOTE %s: %d primitives, %d vertices" % (node.getScriptName(), primitives, vertices))
        shot(picture)
        return primitives, vertices

    def steps():
        view_node(cube)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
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

        section("bevel")
        beveled, _ = yield from cook(bevel, "m414-bevel.png")
        check(beveled == BEVEL_PRIMITIVES, "the bevelled cube has %d primitives (got %d)" % (BEVEL_PRIMITIVES, beveled))

        section("reduce")
        sphere_prims = yield from count(sphere, "Primitives")
        check(sphere_prims > 0, "the sphere has primitives (%d)" % sphere_prims)
        reduced, _ = yield from cook(reduce_node, "m414-reduce.png")
        wanted = sphere_prims * REDUCE_PERCENT / 100.
        check(abs(reduced - wanted) <= REDUCE_TOLERANCE * sphere_prims,
              "the reduce keeps about %g%% of %d primitives (got %d, wanted %g)" % (REDUCE_PERCENT, sphere_prims, reduced, wanted))

        section("remesh")
        remeshed, remesh_vertices = yield from cook(remesh, "m414-remesh.png")
        check(remeshed > 0, "the remesh produces primitives (%d)" % remeshed)
        check(remesh_vertices == 3 * remeshed, "the remesh is only triangles (%d vertices for %d primitives)" % (remesh_vertices, remeshed))
        check(remeshed != sphere_prims, "the remesh changes the primitive count (%d from %d)" % (remeshed, sphere_prims))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
