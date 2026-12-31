"""GeoAttribFromMap turns a painted mask into a point attribute in the real application.

Graph: RotoPaint (a filled rectangle over the left of the format) -> GeoAttribFromMap's Image input;
GeoPrimitive (a card of 16 x 4 cells) -> GeoAttribFromMap (Map Source: Image Input, Export Type:
Float, Export Attribute: density). When GeoScatter has a density attribute knob, a GeoScatter on the
GeoAttribFromMap output follows the density. The Viewer is put on each node in turn and the
Geometry Spreadsheet panel, split beside it, is read.

Checks:
  - GeoAttribFromMap cooks without a persistent error message and writes a density column;
  - density is 1 on the card's leftmost points and 0 on its rightmost ones;
  - with the scatter step, every scattered point lies left of the card's middle.

One screenshot per step goes to $NATRON_GUI_TEST_OUT (default build/gui-test-out/) for sign-off.
Run through Tests/gui/run-gui-test.sh. Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
CARD = 0
CARD_COLUMNS = 16
CARD_ROWS = 4
IMAGE_INPUT = 2
FLOAT = 0
# The mask's right edge, in pixels: left of the middle of any format at least 1280 wide, and right
# of its first sixteenth.
MASK_RIGHT = 400.0
SCATTER_COUNT = 200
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

    _keep = []

    def keep(obj):
        _keep.append(obj)
        return obj

    roto = make("RotoPaint")
    ctx = keep(roto.getRotoContext())
    require(ctx is not None, "RotoPaint has a roto context")
    corners = [(-2000.0, 5000.0), (MASK_RIGHT, 5000.0), (MASK_RIGHT, -2000.0), (-2000.0, -2000.0)]
    bez = keep(ctx.createBezier(corners[0][0], corners[0][1], 1.0))
    for x, y in corners[1:]:
        bez.addControlPoint(x, y)
    bez.setCurveFinished(True)

    card = make("GeoPrimitive")
    card.getParam("type").setValue(CARD)
    card.getParam("cardColumns").setValue(CARD_COLUMNS)
    card.getParam("cardRows").setValue(CARD_ROWS)

    frommap = make("GeoAttribFromMap")
    link(frommap, 0, card)
    link(frommap, 1, roto)
    frommap.getParam("mapSource").setValue(IMAGE_INPUT)
    frommap.getParam("exportType").setValue(FLOAT)
    frommap.getParam("exportAttribute").setValue("density")

    scatter = make("GeoScatter")
    link(scatter, 0, frommap)
    scatter.getParam("count").setValue(SCATTER_COUNT)
    density_knob = None
    for param in scatter.getParams():
        name = param.getScriptName()
        if "density" in name.lower() and "attrib" in name.lower():
            density_knob = name
    if density_knob is not None:
        scatter.getParam(density_knob).setValue("density")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((roto, card, frommap, scatter, viewer)):
        node.setPosition(180 * i, 0)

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
        view_node(card)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the card (%r)" % (view().property("natronSceneError") if view() else None,))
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

        section("attribute from map")
        yield from cook(frommap, "m794-attrib-from-map.png")
        xs = column("P")
        density = column("density")
        check(density is not None, "GeoAttribFromMap writes a density column (columns %r)" % headers())
        card_points = (CARD_COLUMNS + 1) * (CARD_ROWS + 1)
        check(xs is not None and len(xs) == card_points, "the card keeps its %d points" % card_points)
        if density and xs and len(density) == len(xs):
            lo, hi = min(xs), max(xs)
            left = [d for x, d in zip(xs, density) if x <= lo + 1e-6]
            right = [d for x, d in zip(xs, density) if x >= hi - 1e-6]
            check(left and all(abs(d - 1.0) < 1e-3 for d in left), "density is 1 on the card's left edge (%r)" % left)
            check(right and all(abs(d) < 1e-3 for d in right), "density is 0 on the card's right edge (%r)" % right)
            check(all(-1e-6 <= d <= 1.0 + 1e-6 for d in density), "density stays within 0 to 1")

        if density_knob is None:
            report("NOTE GeoScatter has no density attribute knob: the scatter step is skipped")
        elif xs:
            section("scatter by density")
            middle = 0.5 * (min(xs) + max(xs))
            yield from cook(scatter, "m794-scatter-density.png")
            scattered = column("P")
            check(scattered is not None and len(scattered) > 0, "the scatter makes points")
            if scattered:
                outside = [x for x in scattered if x > middle]
                check(not outside, "every scattered point lies left of the card's middle (%d do not)" % len(outside))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
