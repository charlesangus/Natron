"""PyroSource scatters pyro points over a sphere and VolumeRasterizeAttributes turns them into VDB volumes.

Graph: a GeoPrimitive sphere into PyroSource (first attribute set to Flame) into VolumeRasterizeAttributes
into GeoToUSD, merged with a USDCamera looking at the origin, into Viewer1. The sphere stands in for
a torus, as no node builds one. The Geometry Spreadsheet panel, beside the viewer, lists what each node
puts out while the viewer shows it. The script checks:
  - PyroSource's points: about area / separation^2 of them, lying on the sphere, with pscale and the
    flame and temperature attributes (the second entry is Temperature by default) and no density;
  - VolumeRasterizeAttributes' output: one VDB primitive per attribute, named flame and temperature;
  - the scene view, on the GeoToUSD merged with the camera, draws the stage; a click at the centre
    selects a volume and draws its volume guide, and the centre of the framed view differs from its
    corner.
The viewer draws a volume's guide only while the volume is selected.

Screenshots for sign-off: m546-pyro-points, m546-pyro-volumes, m546-pyro-scene.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
CLICK_INTERVAL_S = 0.5
STARTUP_TIMEOUT_S = 60.0
# How far apart two colours must be, summed over the channels, to count as different.
COLOUR_DIFFERENCE = 24
CLASSES = ("Points", "Vertices", "Primitives", "Detail")
SPHERE = 3
SPHERE_RADIUS = 1.0
SPHERE_ROWS = 40
SPHERE_COLUMNS = 40
SEPARATION = 0.1
VOXEL_SIZE = 0.05
# PyroSource's Attribute menu: Custom, Density, Temperature, Flame.
FLAME_ATTRIBUTE = 3
# A scatter's count follows the sphere's faceted area, a little under the true sphere's.
COUNT_TOLERANCE = 0.25
SURFACE_TOLERANCE = 0.05
GRIDS = ["flame", "temperature"]

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QTableView, QToolButton, QWidget

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    SPREADSHEET = "geometrySpreadsheet"

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").set(SPHERE)
    param(sphere, "sphereRadius").set(SPHERE_RADIUS)
    param(sphere, "sphereRows").set(SPHERE_ROWS)
    param(sphere, "sphereColumns").set(SPHERE_COLUMNS)

    source = make("PyroSource", 0, 120)
    require(source.connectInput(0, sphere), "connect the sphere into PyroSource")
    param(source, "attribute1Attribute").set(FLAME_ATTRIBUTE)
    param(source, "particleSeparation").set(SEPARATION)

    raster = make("VolumeRasterizeAttributes", 0, 240)
    require(raster.connectInput(0, source), "connect PyroSource into VolumeRasterizeAttributes")
    param(raster, "attributes").set(" ".join(GRIDS))
    param(raster, "visibleVolumes").set("flame")
    param(raster, "voxelSize").set(VOXEL_SIZE)

    to_usd = make("GeoToUSD", 0, 360)
    require(to_usd.connectInput(0, raster), "connect VolumeRasterizeAttributes into GeoToUSD")
    cam = make("USDCamera", 300, 360)
    cam.getParam("translate").set(0.0, 0.0, 6.0)
    merge = make("USDMerge", 150, 480)
    require(merge.connectInput(0, to_usd), "connect the GeoToUSD into the merge")
    require(merge.connectInput(1, cam), "connect the camera into the merge")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(150, 600)

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        hold(views[0])
        if not views[0].property("natronSceneRecordGuides"):
            views[0].setProperty("natronSceneRecordGuides", True)
            views[0].update()
        return views[0]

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

    def panel_state(name):
        return panel().property("natronGeometrySpreadsheet" + name)

    def sheet():
        return child(QWidget, SPREADSHEET)

    def sheet_state(name):
        return sheet().property("natronGeoSpreadsheet" + name)

    def table():
        return child(QTableView, SPREADSHEET + "Table")

    def class_button(label):
        return child(QToolButton, SPREADSHEET + label)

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

    def numbers(cells):
        try:
            return [float(x) for x in cells] if cells is not None else None
        except ValueError:
            return None

    def show_class(label):
        class_button(label).click()
        return sheet_state("Class") == label

    def class_counts():
        counts = {}
        for label in CLASSES:
            text = class_button(label).text()
            try:
                counts[label] = int(text.split()[-1])
            except (ValueError, IndexError):
                counts[label] = text
        return counts

    def settled():
        return not panel_state("Busy") and table().isVisible()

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

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def volume_guides():
        v = view()
        entries = (v.property("natronSceneGuides") if v is not None else None) or []
        return [str(e[0]) for e in entries if str(e[1]) == "volume"]

    def selection():
        v = view()
        return [str(p) for p in (v.property("natronSceneSelection") if v is not None else None) or []]

    def click_centre(v):
        centre = v.rect().center()
        for kind, buttons in ((QEvent.MouseButtonPress, Qt.LeftButton), (QEvent.MouseButtonRelease, Qt.NoButton)):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(centre), QPointF(v.mapToGlobal(centre)), Qt.LeftButton,
                                                  buttons, Qt.NoModifier))

    def picks_volume():
        """A poll that clicks the centre of the view until a paint shows a selected volume with its guide drawn.

        It clicks again every CLICK_INTERVAL_S, as a pick made before the scene caught up selects nothing.
        """
        state = {"at": 0.0, "paints": 0}

        def poll():
            v = view()
            if v is None or not scene_drawn():
                return False
            paints = int(v.property("natronScenePaintCount") or 0)
            picked = selection()
            if state["at"] and picked and paints > state["paints"]:
                if any(path in picked for path in volume_guides()):
                    return True
            if time.time() - state["at"] > CLICK_INTERVAL_S:
                if not state["at"]:
                    state["paints"] = paints
                click_centre(v)
                state["at"] = time.time()
            v.update()
            return False

        return poll

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def rgb(image, x, y):
        c = image.pixelColor(x, y)
        return (c.red(), c.green(), c.blue())

    def differs(a, b):
        return sum(abs(p - q) for p, q in zip(a, b)) > COLOUR_DIFFERENCE

    def frame(v):
        v.activateWindow()
        v.setFocus()
        QTest.keyClick(v, Qt.Key_A)
        return settle()

    def report_message(node):
        message = node.getPersistentMessage()
        report("NOTE %s message: %r" % (node.getScriptName(), message))

    def points_listed():
        return settled() and class_counts().get("Points", 0) > 0 and "flame" in headers()

    def points_section():
        section("PyroSource points")
        view_node(source)
        ok = yield ("until", lambda: points_listed() if show_class("Points") else False, POLL_TIMEOUT_S)
        names = headers()
        report_message(source)
        report("NOTE PyroSource point columns: %r" % (names,))
        check(ok, "the points list the flame and temperature attributes (columns %r)" % (names,))
        counts = class_counts()
        area = 4.0 * math.pi * SPHERE_RADIUS * SPHERE_RADIUS
        expected = area / (SEPARATION * SEPARATION)
        report("NOTE PyroSource points %r, expected about %.0f" % (counts.get("Points"), expected))
        check(isinstance(counts.get("Points"), int) and abs(counts["Points"] - expected) <= COUNT_TOLERANCE * expected,
              "the scatter gives about area / separation^2 points (got %r, expected %.0f)" % (counts.get("Points"), expected))
        check("pscale" in names, "the points have pscale")
        check("temperature" in names, "the points have temperature")
        check("density" not in names, "the attribute list has no density")
        flame = numbers(column_cells("flame"))
        check(bool(flame) and all(x > 0.0 for x in flame), "every point has a positive flame")
        coords = [numbers(column_cells("P[%s]" % axis)) for axis in "xyz"]
        if all(coords):
            radii = [math.sqrt(x * x + y * y + z * z) for x, y, z in zip(*coords)]
            low, high = min(radii), max(radii)
            report("NOTE point distance from the centre %.3f to %.3f" % (low, high))
            check(low >= SPHERE_RADIUS * (1.0 - SURFACE_TOLERANCE) and high <= SPHERE_RADIUS * (1.0 + SURFACE_TOLERANCE),
                  "the points lie on the sphere (%.3f to %.3f)" % (low, high))
        else:
            check(False, "the points list P (columns %r)" % (names,))
        yield settle()
        shot("m546-pyro-points.png")

    def volumes_section():
        section("VolumeRasterizeAttributes volumes")
        view_node(raster)
        ok = yield ("until", lambda: settled() and class_counts().get("Primitives") == len(GRIDS), POLL_TIMEOUT_S)
        report_message(raster)
        check(ok, "the rasterize output is one VDB primitive per attribute (got %r)" % (class_counts(),))
        check(show_class("Primitives"), "the Primitives class is shown")
        names = headers()
        report("NOTE volume primitive columns: %r" % (names,))
        cells = column_cells("name")
        report("NOTE volume names %r" % (cells,))
        check(cells is not None and sorted(cells) == sorted(GRIDS),
              "the volumes are named after the attributes (got %r)" % (cells,))
        counts = class_counts()
        check(counts.get("Points") == len(GRIDS) and counts.get("Primitives") == len(GRIDS),
              "the output holds only the volumes, one anchor point each (got %r)" % (counts,))
        yield settle()
        shot("m546-pyro-volumes.png")

    def scene_section():
        section("scene view")
        view_node(merge)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the stage (%r)" % (v.property("natronSceneError") if v else None,))
        yield frame(v)
        ok = yield ("until", picks_volume(), POLL_TIMEOUT_S)
        check(ok, "a click at the centre selects a volume and draws its guide (selection %r, volume guides %r)"
              % (selection(), volume_guides()))
        check(len(volume_guides()) >= 1, "the stage holds volumes (guides %r)" % (volume_guides(),))
        yield settle()
        shot("m546-pyro-scene.png")
        v = view()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(top_left.x(), top_left.y(), v.width(), v.height())
        path = os.path.join(OUT, "m546-pyro-scene_view.png")
        image.save(path)
        report("SHOT " + path)
        centre = rgb(image, image.width() // 2, image.height() // 2)
        corner = rgb(image, image.width() // 10, image.height() // 10)
        report("NOTE scene centre %r, corner %r" % (centre, corner))
        check(differs(centre, corner), "the volumes cover the centre of the view")

    def steps():
        view_node(source)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the points")
        require(panel() is not None, "the Geometry Spreadsheet panel exists")

        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("geometrySpreadsheet", split), "move the Geometry Spreadsheet panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible(), POLL_TIMEOUT_S)
        require(ok, "the panel shows")
        require(sheet() is not None and table() is not None, "the panel has its table")
        require(all(class_button(label) is not None for label in CLASSES), "the panel has its class bar")

        yield from points_section()
        yield from volumes_section()
        yield from scene_section()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
