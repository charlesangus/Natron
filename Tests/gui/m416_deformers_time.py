"""The deformer and time nodes cook in the real application and move the geometry the way they promise.

Chains, each viewed in turn with the Geometry Spreadsheet panel split beside the viewer:
  - GeoPrimitive cylinder -> GeoBend (90 degrees) -> GeoLattice, whose rest lattice is a GeoPrimitive box
    around the cylinder and whose deformed lattice is that box through a GeoTransform translate;
  - GeoPrimitive grid -> GeoPointDeform, whose rest points are the grid and whose deformed points are the grid
    through a GeoTransform rotate;
  - GeoPrimitive sphere -> GeoTransform with a translate keyed on frames 1 and 10 -> GeoTrail (Preserve
    Original, length 3), a second GeoTrail (Compute Velocity) and GeoTimeShift (offset -1);
  - GeoPrimitive grid -> GeoMountain.

Checks:
  - every node cooks without a persistent error message;
  - GeoBend changes the bounds of P;
  - GeoLattice moves every point by the translate of the deformed lattice;
  - GeoPointDeform changes P and keeps the point count;
  - at frame 5 GeoTrail Preserve Original outputs four times the input's points, and Compute Velocity writes a
    non-zero v;
  - GeoTimeShift at frame 5 outputs the animated input of frame 4;
  - GeoMountain lifts the flat grid out of its plane.

One screenshot per node goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off. Run through
Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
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
CYLINDER = 4
GRID = 1
POINTS_CLASS = "Points"
LATTICE_SHIFT = 0.5
TRAIL_LENGTH = 3
FRAME = 5
TOLERANCE = 1e-3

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

    def primitive(kind):
        node = make("GeoPrimitive")
        node.getParam("type").setValue(kind)
        return node

    def transform(source):
        node = make("GeoTransform")
        link(node, 0, source)
        return node

    cylinder = primitive(CYLINDER)
    cylinder.getParam("cylinderHeight").setValue(2.)

    bend = make("GeoBend")
    bend.getParam("captureOrigin").set(0., -1., 0.)
    bend.getParam("captureDirection").set(0., 1., 0.)
    bend.getParam("captureLength").setValue(2.)
    bend.getParam("bend").setValue(90.)
    link(bend, 0, cylinder)

    rest_box = primitive(CUBE)
    rest_box.getParam("cubeSize").set(8., 8., 8.)
    rest_box.getParam("cubeSubdivisions").set(2, 2, 2)
    deformed_box = transform(rest_box)
    deformed_box.getParam("translate").set(LATTICE_SHIFT, 0., 0.)

    lattice = make("GeoLattice")
    lattice.getParam("mode").setValue(0)
    lattice.getParam("divisions").set(2, 2, 2)
    link(lattice, 0, bend)
    link(lattice, 1, rest_box)
    link(lattice, 2, deformed_box)

    grid = primitive(GRID)
    turned = transform(grid)
    turned.getParam("rotate").set(0., 45., 0.)
    point_deform = make("GeoPointDeform")
    link(point_deform, 0, grid)
    link(point_deform, 1, grid)
    link(point_deform, 2, turned)

    ball = primitive(SPHERE)
    ball.getParam("sphereRows").setValue(6)
    ball.getParam("sphereColumns").setValue(6)
    mover = transform(ball)
    for dim, (first, last) in enumerate(((0., 4.), (0., 1.), (0., 0.))):
        mover.getParam("translate").setValueAtTime(first, 1, dim)
        mover.getParam("translate").setValueAtTime(last, 10, dim)

    trail = make("GeoTrail")
    trail.getParam("resultType").setValue(0)
    trail.getParam("trailLength").setValue(TRAIL_LENGTH)
    link(trail, 0, mover)

    velocity = make("GeoTrail")
    velocity.getParam("resultType").setValue(3)
    link(velocity, 0, mover)

    shift = make("GeoTimeShift")
    shift.getParam("method").setValue(1)
    shift.getParam("offset").setValue(-1.)
    link(shift, 0, mover)

    flat = primitive(GRID)
    mountain = make("GeoMountain")
    mountain.getParam("height").setValue(1.)
    mountain.getParam("elementSize").setValue(1.)
    mountain.getParam("direction").setValue(1)
    mountain.getParam("directionVector").set(0., 1., 0.)
    link(mountain, 0, flat)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((cylinder, bend, rest_box, deformed_box, lattice, grid, turned, point_deform, ball, mover, trail,
                              velocity, shift, flat, mountain, viewer)):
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

    def component(name, axis):
        """The numbers of the table's column for the axis ("x", "y" or "z") of the tuple attribute name."""
        return column(name + "[" + axis + "]")

    def bounds(name):
        """(min, max) of every component of attribute name, or None when a component is missing."""
        found = [component(name, a) for a in "xyz"]
        if any(c is None or not c for c in found):
            return None
        return [(min(c), max(c)) for c in found]

    def mean(values):
        return sum(values) / len(values)

    def seek(frame):
        app.getViewer(viewer.getScriptName()).seek(frame)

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
        takes the screenshot picture (none when picture is empty)."""
        view_node(node)
        name = node.getScriptName()
        show_points()
        ok = yield ("until", lambda: shown_node() == name and settled(), POLL_TIMEOUT_S)
        check(ok, "the spreadsheet lists %s" % name)
        yield ("sleep", SETTLE_MS)
        message = node.getPersistentMessage() or ""
        check(not message, "%s cooks without error (%r)" % (name, message))
        report("NOTE %s point columns: %r" % (name, headers()))
        if picture:
            shot(picture)

    def steps():
        view_node(cylinder)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the cylinder (%r)" % (view().property("natronSceneError") if view() else None,))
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
        seek(1)

        section("bend")
        yield from cook(cylinder, "")
        before = bounds("P")
        yield from cook(bend, "m416-bend.png")
        bent = bounds("P")
        check(before is not None and bent is not None, "the cylinder and the bend list P")
        if before and bent:
            check(any(abs(a[0] - b[0]) > TOLERANCE or abs(a[1] - b[1]) > TOLERANCE for a, b in zip(before, bent)),
                  "the bend changes the bounds of P (%r to %r)" % (before, bent))

        section("lattice")
        bent_x = component("P", "x")
        yield from cook(lattice, "m416-lattice.png")
        moved_x = component("P", "x")
        check(bent_x is not None and moved_x is not None and len(bent_x) == len(moved_x),
              "the lattice keeps the bent cylinder's points")
        if bent_x and moved_x and len(bent_x) == len(moved_x):
            offsets = [b - a for a, b in zip(bent_x, moved_x)]
            check(all(abs(o - LATTICE_SHIFT) < 0.05 for o in offsets),
                  "the lattice translates every point by %g in X (offsets %g to %g)" % (LATTICE_SHIFT, min(offsets), max(offsets)))

        section("pointdeform")
        yield from cook(grid, "")
        rest_x = component("P", "x")
        rest_z = component("P", "z")
        yield from cook(point_deform, "m416-pointdeform.png")
        turned_x = component("P", "x")
        turned_z = component("P", "z")
        check(rest_x is not None and turned_x is not None and len(rest_x) == len(turned_x), "the point deform keeps the grid's points")
        if rest_x and turned_x and len(rest_x) == len(turned_x):
            changed = max(abs(a - b) for a, b in zip(rest_x + rest_z, turned_x + turned_z))
            check(changed > 0.05, "the rotated deformed points change P (largest move %g)" % changed)

        section("trail")
        seek(FRAME)
        yield ("sleep", SETTLE_MS)
        yield from cook(mover, "")
        input_points = component("P", "x")
        check(input_points is not None and len(input_points) > 0, "the animated sphere lists its points")
        yield from cook(trail, "m416-trail.png")
        trailed = component("P", "x")
        check(trailed is not None and input_points is not None and len(trailed) == (TRAIL_LENGTH + 1) * len(input_points),
              "Preserve Original with length %d gives %d times the points (%r from %r)"
              % (TRAIL_LENGTH, TRAIL_LENGTH + 1, None if trailed is None else len(trailed), None if input_points is None else len(input_points)))

        section("velocity")
        yield from cook(velocity, "m416-trail-velocity.png")
        speeds = [component("v", a) for a in "xyz"]
        check(all(s is not None for s in speeds), "Compute Velocity writes the v point attribute")
        if all(s is not None for s in speeds):
            check(max(abs(x) for s in speeds for x in s) > 1e-6, "the velocity of the moving points is not zero")

        section("timeshift")
        yield from cook(mover, "")
        now_x = component("P", "x")
        yield from cook(shift, "m416-timeshift.png")
        shifted_x = component("P", "x")
        check(now_x is not None and shifted_x is not None and len(now_x) == len(shifted_x), "GeoTimeShift keeps the points")
        if now_x and shifted_x and len(now_x) == len(shifted_x):
            check(mean(shifted_x) < mean(now_x) - TOLERANCE,
                  "offset -1 outputs the earlier position (mean X %g, input %g)" % (mean(shifted_x), mean(now_x)))

        section("mountain")
        yield from cook(flat, "")
        flat_y = component("P", "y")
        yield from cook(mountain, "m416-mountain.png")
        raised_y = component("P", "y")
        check(flat_y is not None and raised_y is not None and len(flat_y) == len(raised_y), "GeoMountain keeps the grid's points")
        if flat_y and raised_y and len(flat_y) == len(raised_y):
            check(spread(flat_y) < TOLERANCE and spread(raised_y) > TOLERANCE,
                  "the mountain lifts the flat grid (Y spread %g to %g)" % (spread(flat_y), spread(raised_y)))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
