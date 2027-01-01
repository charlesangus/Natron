"""The scatter workflow example, end to end in the GUI.

Builds the graph of examples/scatter-workflow/make_example.py (terrain, painted area, projection-plane
scatter, three masks, prune, point transform, cluster, prototypes, frustum cull and copies of three small
shapes), paints an area across the middle of the terrain in GeoPaintSurface1 through the 3D view, and
checks:
  - every node cooks without an error or warning once the area is painted, and the Viewer draws the
    scene in Storm with no scene error;
  - lifting the terrain's far corner (GeoPeak1 Distance) moves points there and leaves every point
    away from it exactly where it was, with the same id (compared through the Geometry Spreadsheet on
    the culled points);
  - captioned screenshots of the scattered shapes before and after the edit.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())
sys.path.insert(0, os.path.join(ROOT, "Tests", "gui"))
sys.path.insert(0, os.path.join(ROOT, "examples", "scatter-workflow"))
os.environ["NATRON_EXAMPLE_NO_RUN"] = "1"

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 800
# Navigation preset whose drags all need Alt, so a plain drag reaches the brush.
ALT_NAVIGATION_PRESET = 1
DRAG_STEPS = 40
SPREADSHEET = "geometrySpreadsheet"
CORNER_LIFT = 1.5
# Points this far inside the corner's edge may change: the terrain's normals and slope mask there
# follow the lifted points next to them.
CORNER_MARGIN = 1.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QColor, QGuiApplication, QMouseEvent, QPainter
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QTableView, QToolButton, QWidget

    import make_example
    from guitest import OUT, check, finish, node_error, report, require, run, section, viewer_up, widgets_of

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(ALT_NAVIGATION_PRESET)

    try:
        nodes = make_example.build(app)
    except RuntimeError as e:
        require(False, "build the example graph: %s" % e)
    viewer = nodes["viewer"]
    require(viewer is not None, "the example has a Viewer")
    area = nodes["area"]
    corner = nodes["corner"]
    area_name = area.getScriptName()

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(k, modifiers=Qt.NoModifier):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def mouse(kind, pos, button, buttons, modifiers=Qt.NoModifier):
        v = view()
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers))

    def drag(start, end):
        mouse(QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(QEvent.MouseMove, start + (end - start) * (float(i) / DRAG_STEPS), Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def view_node(node):
        # connectInput refuses an input that is already connected.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())

    def problems():
        found = []
        for role, node in sorted(nodes.items()):
            if node is None or role == "viewer":
                continue
            message = node_error(node)
            if message:
                found.append("%s: %s" % (node.getScriptName(), message))
        return found

    def captioned_shot(name, caption):
        v = view()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(top_left.x(), top_left.y(), v.width(), v.height())
        painter = QPainter(image)
        painter.fillRect(0, 0, image.width(), 28, QColor(0, 0, 0, 180))
        painter.setPen(QColor(255, 255, 255))
        painter.drawText(8, 19, caption)
        painter.end()
        path = os.path.join(OUT, name + ".png")
        report("NOTE caption %s: %s" % (name, caption))
        report(("SHOT " if image.save(path) else "NOTE could not save ") + path)

    # Geometry Spreadsheet

    _found = {}

    def found_panel(k, class_name):
        if k not in _found:
            panels = widgets_of(class_name)
            if panels:
                _found[k] = hold(panels[0])
        return _found.get(k)

    def child_of(p, cls, name):
        if name not in _found:
            try:
                c = hold(p.findChild(cls, name)) if p is not None else None
            except RuntimeError:
                return None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def sheet_panel():
        return found_panel("sheetPanel", "GeoSpreadsheetPanel")

    def sheet():
        return child_of(sheet_panel(), QWidget, SPREADSHEET)

    def table():
        return child_of(sheet_panel(), QTableView, SPREADSHEET + "Table")

    def class_button(label):
        return child_of(sheet_panel(), QToolButton, SPREADSHEET + label)

    def show_spreadsheet():
        if sheet_panel() is not None and sheet_panel().isVisible():
            return True
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("geometrySpreadsheet", split), "move the Geometry Spreadsheet panel beside the viewer")
        return False

    def show_points():
        b = class_button("Points")
        if b is None:
            return False
        b.click()
        return sheet().property("natronGeoSpreadsheetClass") == "Points"

    def rows():
        """{id: (P[x], P[y], P[z]) as shown}, or None while the table is not ready."""
        t = table()
        if t is None or not t.isVisible() or sheet_panel().property("natronGeometrySpreadsheetBusy"):
            return None
        m = t.model()
        names = [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]
        if not all(n in names for n in ("id", "P[x]", "P[y]", "P[z]")):
            return None
        columns = [names.index(n) for n in ("id", "P[x]", "P[y]", "P[z]")]
        out = {}
        for r in range(m.rowCount()):
            values = [str(m.index(r, c).data()) for c in columns]
            out[values[0]] = tuple(values[1:])
        return out if out else None

    def away_from_corner(p):
        limit = make_example.CORNER - CORNER_MARGIN
        return float(p[0]) < limit or float(p[2]) < limit

    def in_corner(p):
        return float(p[0]) > make_example.CORNER and float(p[2]) > make_example.CORNER

    def steps():
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the example (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

        section("paint the area")
        open_panel(area)
        ok = yield ("until", lambda: str(prop("natronGeoPaintSurfaceTarget", "") or "") == area_name, POLL_TIMEOUT_S)
        require(ok, "with its settings panel open the view paints %s" % area_name)
        # Both diagonals of the view, so the band reaches the corner GeoPeak1 lifts whichever way the
        # top view faces.
        v = view()
        w, h = v.width(), v.height()
        drag(QPoint(w // 10, h // 10), QPoint(9 * w // 10, 9 * h // 10))
        drag(QPoint(9 * w // 10, h // 10), QPoint(w // 10, 9 * h // 10))
        ok = yield ("until", lambda: int(prop("natronGeoPaintSurfaceStrokes", 0) or 0) >= 2
                    and int(prop("natronGeoPaintSurfacePolygons", 0) or 0) >= 1, POLL_TIMEOUT_S)
        require(ok, "a drag paints the area (%r polygons)" % (prop("natronGeoPaintSurfacePolygons"),))
        report("NOTE painted area %r" % (prop("natronGeoPaintSurfaceArea"),))

        section("render")
        ok = yield ("until", lambda: scene_drawn() and not problems(), POLL_TIMEOUT_S)
        check(ok, "every node cooks cleanly and Storm draws the scene (%r, %r)" % (problems(), prop("natronSceneError")))
        yield settle()
        captioned_shot("m1116-workflow-top", "Shapes scattered inside the painted band, thinned by noise and slope")

        section("terrain edit")
        view_node(nodes["cull"])
        if not show_spreadsheet():
            ok = yield ("until", lambda: sheet_panel() is not None and sheet_panel().isVisible(), POLL_TIMEOUT_S)
            require(ok, "the Geometry Spreadsheet panel shows")
        ok = yield ("until", show_points, POLL_TIMEOUT_S)
        require(ok, "the spreadsheet shows the points")
        ok = yield ("until", lambda: rows() is not None, POLL_TIMEOUT_S)
        require(ok, "the spreadsheet lists the culled points with their id")
        before = rows()
        report("NOTE %d points before the edit, %d in the corner" % (len(before), sum(1 for p in before.values() if in_corner(p))))
        check(any(in_corner(p) for p in before.values()), "some culled points lie in the corner the edit lifts")

        corner.getParam("distance").setValue(CORNER_LIFT)
        ok = yield ("until", lambda: rows() is not None and rows() != before, POLL_TIMEOUT_S)
        after = rows()
        check(ok, "lifting the corner changes the points there")
        kept_before = dict((k, p) for k, p in before.items() if away_from_corner(p))
        kept_after = dict((k, p) for k, p in (after or {}).items() if away_from_corner(p))
        moved = [k for k in kept_before if kept_after.get(k) != kept_before[k]]
        added = [k for k in kept_after if k not in kept_before]
        report("NOTE %d points away from the corner; %d moved or went, %d came" % (len(kept_before), len(moved), len(added)))
        check(kept_before and not moved and not added,
              "every point away from the corner stays exactly where it was (moved %r, new %r)" % (moved[:5], added[:5]))
        check(not problems(), "the edit cooks cleanly (%r)" % (problems(),))

        view_node(nodes["scene"])
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "Storm draws the edited scene (%r)" % (prop("natronSceneError"),))
        yield settle()
        captioned_shot("m1116-workflow-corner", "The far corner lifted: only the shapes there move")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
