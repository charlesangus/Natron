"""The geometry attribute nodes cook in the real application and write the attributes they promise.

Graph: GeoPrimitive (sphere) -> GeoMeasure (mean curvature on points) = measure; GeoScatter on the
sphere -> GeoAttribTransfer (Destination: the scatter, Source: measure) -> GeoAttribNoise (adds noise to
curvature) -> GeoAttribBlur (proximity mode, smooths curvature). Also GeoRay (scatter onto the sphere),
GeoAttribRandomize on the scatter, GeoConnectivity on a GeoMerge of the sphere and a cube, and GeoSort
(random point order) on the scatter. The Viewer is put on each node in turn and the Geometry Spreadsheet
panel, split beside it, is read.

Checks:
  - every node cooks without a persistent error message;
  - GeoMeasure's curvature is a point attribute that is not constant over the sphere's points;
  - the transfer puts a non-constant curvature on every scatter point;
  - the noise changes it, the blur then smooths it (its spread falls);
  - GeoRay finds a hit (dist 0, never -1) for every point lying on the collision sphere;
  - GeoAttribRandomize writes a non-constant random attribute within its range;
  - GeoConnectivity numbers the sphere and the cube as two pieces;
  - GeoSort keeps the point count and reorders the points.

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
SCATTER_COUNT = 300
PROXIMITY_RADIUS = 0.6
BLUR_ITERATIONS = 3
NOISE_AMPLITUDE = 0.5
SPHERE = 3
CUBE = 2
POINTS_CLASS = "Points"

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

    sphere = make("GeoPrimitive")
    sphere.getParam("type").setValue(SPHERE)

    measure = make("GeoMeasure")
    measure.getParam("elementType").setValue(0)
    measure.getParam("measure").setValue(3)
    measure.getParam("curvatureType").setValue(1)
    link(measure, 0, sphere)

    scatter = make("GeoScatter")
    scatter.getParam("generate").setValue(0)
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("totalCount").setValue(SCATTER_COUNT)
    link(scatter, 0, sphere)

    transfer = make("GeoAttribTransfer")
    transfer.getParam("pointAttributes").setValue("curvature")
    link(transfer, 0, scatter)
    link(transfer, 1, measure)

    noise = make("GeoAttribNoise")
    noise.getParam("attributes").setValue("curvature")
    noise.getParam("operation").setValue(1)
    noise.getParam("amplitude").setValue(NOISE_AMPLITUDE)
    noise.getParam("frequency").set(2., 2., 2.)
    link(noise, 0, transfer)

    blur = make("GeoAttribBlur")
    blur.getParam("attributes").setValue("curvature")
    blur.getParam("mode").setValue(1)
    blur.getParam("proximityRadius").setValue(PROXIMITY_RADIUS)
    blur.getParam("iterations").setValue(BLUR_ITERATIONS)
    blur.getParam("stepSize").setValue(1.)
    link(blur, 0, noise)

    ray = make("GeoRay")
    ray.getParam("method").setValue(0)
    ray.getParam("putHitDistance").setValue(True)
    link(ray, 0, scatter)
    link(ray, 1, sphere)

    randomize = make("GeoAttribRandomize")
    randomize.getParam("attribute").setValue("random")
    randomize.getParam("minimum").setValue(2.)
    randomize.getParam("maximum").setValue(3.)
    link(randomize, 0, scatter)

    cube = make("GeoPrimitive")
    cube.getParam("type").setValue(CUBE)
    moved = make("GeoTransform")
    moved.getParam("translate").set(5., 0., 0.)
    link(moved, 0, cube)
    merged = make("GeoMerge")
    link(merged, 0, sphere)
    link(merged, 1, moved)
    connectivity = make("GeoConnectivity")
    connectivity.getParam("attribute").setValue("piece")
    connectivity.getParam("connectivityType").setValue(0)
    link(connectivity, 0, merged)

    sort = make("GeoSort")
    sort.getParam("pointSort").setValue(2)
    sort.getParam("seed").setValue(7)
    link(sort, 0, scatter)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((sphere, measure, scatter, transfer, noise, blur, ray, randomize, cube, moved, merged, connectivity, sort, viewer)):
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

    def spread(values):
        return max(values) - min(values)

    def view_node(node):
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "view " + node.getScriptName())

    def show_points():
        button = child(QToolButton, "geometrySpreadsheet" + POINTS_CLASS)
        require(button is not None, "the spreadsheet has a Points button")
        button.click()

    def cook(node, picture):
        """Views node, waits for the spreadsheet to list its points, checks it reports no error and
        takes the screenshot picture."""
        view_node(node)
        name = node.getScriptName()
        show_points()
        ok = yield ("until", lambda: shown_node() == name and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists %s" % name)
        yield ("sleep", SETTLE_MS)
        message = node.getPersistentMessage() or ""
        check(not message, "%s cooks without error (%r)" % (name, message))
        report("NOTE %s point columns: %r" % (name, headers()))
        shot(picture)

    def steps():
        view_node(sphere)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the sphere (%r)" % (view().property("natronSceneError") if view() else None,))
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

        section("measure")
        yield from cook(measure, "m415-measure.png")
        curvature = column("curvature")
        check(curvature is not None and len(curvature) > 0, "GeoMeasure writes a curvature point attribute")
        if curvature:
            check(spread(curvature) > 1e-6, "the sphere's curvature is not constant (spread %g)" % spread(curvature))

        section("transfer")
        yield from cook(transfer, "m415-transfer.png")
        transferred = column("curvature")
        check(transferred is not None and len(transferred) == SCATTER_COUNT,
              "the transfer puts curvature on all %d scatter points (got %r)" % (SCATTER_COUNT, None if transferred is None else len(transferred)))
        if transferred:
            check(spread(transferred) > 1e-6, "the transferred curvature is not constant (spread %g)" % spread(transferred))

        section("noise")
        yield from cook(noise, "m415-noise.png")
        noisy = column("curvature")
        check(noisy is not None and len(noisy) == SCATTER_COUNT, "the noise keeps the scatter points")
        if noisy and transferred and len(noisy) == len(transferred):
            check(noisy != transferred, "the noise changes the curvature")
            check(spread(noisy) > 1e-6, "the noisy curvature is not constant (spread %g)" % spread(noisy))

        section("blur")
        yield from cook(blur, "m415-blur.png")
        blurred = column("curvature")
        check(blurred is not None and len(blurred) == SCATTER_COUNT, "the blur keeps the scatter points")
        if blurred and noisy and len(blurred) == len(noisy):
            check(blurred != noisy, "the blur changes the curvature")
            check(spread(blurred) > 1e-9, "the blurred curvature is not constant (spread %g)" % spread(blurred))
            check(spread(blurred) < spread(noisy), "the blur smooths the curvature (spread %g from %g)" % (spread(blurred), spread(noisy)))

        section("ray")
        yield from cook(ray, "m415-ray.png")
        hits = column("dist")
        check(hits is not None and len(hits) == SCATTER_COUNT, "GeoRay writes dist on every point")
        if hits:
            check(min(hits) >= 0. and max(hits) < 0.01, "every point on the collision sphere hits it (dist %g to %g)" % (min(hits), max(hits)))

        section("randomize")
        yield from cook(randomize, "m415-randomize.png")
        random = column("random")
        check(random is not None and len(random) == SCATTER_COUNT, "GeoAttribRandomize writes random on every point")
        if random:
            check(spread(random) > 0.1, "the random values vary (spread %g)" % spread(random))
            check(min(random) >= 2. and max(random) <= 3., "the random values stay within Minimum and Maximum (%g to %g)" % (min(random), max(random)))

        section("connectivity")
        yield from cook(connectivity, "m415-connectivity.png")
        pieces = column("piece")
        check(pieces is not None, "GeoConnectivity writes piece on the points")
        if pieces:
            check(sorted(set(pieces)) == [0., 1.], "the sphere and the cube are two pieces (got %r)" % (sorted(set(pieces)),))

        section("sort")
        yield from cook(sort, "m415-sort.png")
        view_node(scatter)
        ok = yield ("until", lambda: shown_node() == scatter.getScriptName() and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists the scatter")
        original = column("P")
        view_node(sort)
        ok = yield ("until", lambda: shown_node() == sort.getScriptName() and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists the sort again")
        reordered = column("P")
        check(reordered is not None and original is not None and len(reordered) == len(original) == SCATTER_COUNT,
              "GeoSort keeps the point count")
        if reordered and original and len(reordered) == len(original):
            check(reordered != original, "the random sort reorders the points")
            check(sorted(reordered) == sorted(original), "the sorted points are the same points")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
