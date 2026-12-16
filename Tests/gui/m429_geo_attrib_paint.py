"""Painting point attributes with GeoAttribPaint in the 3D view.

Graph: GeoPrimitive (grid, GRID_DIVISIONS x GRID_DIVISIONS) -> GeoAttribPaint -> Viewer1, and
GeoAttribPaint -> GeoToUSD. The view is put in the top orthographic view (C) and framed (A), so
the grid fills it with the view's middle row on the grid's z = 0 row. Point values are read back
from the Geometry Spreadsheet panel, which shows the viewed node's output.

Checks:
  - (a) with the node's settings panel open, hovering the grid draws the brush cursor
    (natronGeoAttribPaintCursor) and the HUD names the operation and attribute; a left drag across
    the middle row paints Cd red there and leaves points beyond the brush white;
  - (b) Undo in the Edit menu takes the whole stroke back in one step, to white;
  - Ctrl+Z pressed while the pen is down undoes nothing;
  - (c) a "float mask" row added to the attribute table and chosen in Attribute shows grey; a left
    drag paints the mask to 1, a Shift drag smooths it, a Ctrl drag erases it back to 0;
  - (d) with Show Brush Path on, the open stroke's path is drawn during a drag;
  - (e) with the panel closed the node is no longer painted and the view shows the real Cd;
  - (f) saved and reopened, Cd matches, with Save Point Cache to Project on (bakedGeometry
    written) and off;
  - (g) the GeoToUSD mesh lists primvars:mask in the Scene Graph inspector's Attributes tab.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and
results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
LOAD_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
# Navigation preset whose drags all need Alt, so plain, Shift and Ctrl drags reach the brush.
ALT_NAVIGATION_PRESET = 1
GRID_DIVISIONS = 10
GRID_POINTS = (GRID_DIVISIONS + 1) * (GRID_DIVISIONS + 1)
RADIUS = 0.15
DRAG_STEPS = 40
MESH = "/geo/mesh_0"
SPREADSHEET = "geometrySpreadsheet"
TWO_ATTRIBUTES = "<type>color</type><name>Cd</name><type>float</type><name>mask</name>"

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, QModelIndex, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import (QApplication, QComboBox, QLabel, QLineEdit, QMainWindow, QMessageBox, QPushButton,
                                   QTabWidget, QTableView, QToolButton, QTreeView, QWidget)

    import guitest
    from guitest import OUT, check, finish, menu_of, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    work_dir = os.path.join(OUT, "fixtures", "m429")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(ALT_NAVIGATION_PRESET)

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(1)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)
    paint = make("GeoAttribPaint")
    require(paint.connectInput(0, grid), "connect the GeoAttribPaint to the grid")
    paint.getParam("radius").setValue(RADIUS)
    to_usd = make("GeoToUSD")
    # The Path Prefix default follows the node name; pin it so MESH is stable.
    to_usd.getParam("pathPrefix").setValue("/geo")
    require(to_usd.connectInput(0, paint), "connect the GeoToUSD to the GeoAttribPaint")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    grid.setPosition(0, 0)
    paint.setPosition(0, 120)
    to_usd.setPosition(200, 240)
    viewer.setPosition(0, 240)
    paint_name = paint.getScriptName()

    _held = []
    state = {}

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

    def hover(pos):
        mouse(QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()

    def press(pos, modifiers=Qt.NoModifier, button=Qt.LeftButton):
        mouse(QEvent.MouseButtonPress, pos, button, button, modifiers)

    def moves(start, end, modifiers=Qt.NoModifier, button=Qt.LeftButton, steps=DRAG_STEPS):
        for i in range(1, steps + 1):
            mouse(QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, button, modifiers)

    def release(pos, modifiers=Qt.NoModifier, button=Qt.LeftButton):
        mouse(QEvent.MouseButtonRelease, pos, button, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def drag(start, end, modifiers=Qt.NoModifier, button=Qt.LeftButton):
        press(start, modifiers, button)
        moves(start, end, modifiers, button)
        release(end, modifiers, button)

    def across(dy=0):
        """A drag across the whole view, dy pixels below its middle row."""
        v = view()
        y = v.height() // 2 + dy
        return QPoint(8, y), QPoint(v.width() - 8, y)

    # Panels

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def target():
        return str(prop("natronGeoAttribPaintTarget", "") or "")

    def cursor():
        return list(prop("natronGeoAttribPaintCursor", []) or [])

    def edit_menu_actions():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    return menu.actions()
        return []

    def undo_action():
        for a in edit_menu_actions():
            if a.text().replace("&", "").startswith("Undo"):
                return a
        return None

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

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

    # Geometry Spreadsheet

    def sheet_panel():
        return found_panel("sheetPanel", "GeoSpreadsheetPanel")

    def sheet():
        return child_of(sheet_panel(), QWidget, SPREADSHEET)

    def table():
        return child_of(sheet_panel(), QTableView, SPREADSHEET + "Table")

    def class_button(label):
        return child_of(sheet_panel(), QToolButton, SPREADSHEET + label)

    def headers():
        m = table().model()
        return [str(m.headerData(c, Qt.Horizontal)) for c in range(m.columnCount())]

    def column(name):
        """The column's values as floats, or None while it is missing or not numbers."""
        t = table()
        if t is None or not t.isVisible() or sheet_panel().property("natronGeometrySpreadsheetBusy"):
            return None
        m = t.model()
        names = headers()
        if name not in names:
            return None
        c = names.index(name)
        try:
            return [float(m.index(r, c).data()) for r in range(m.rowCount())]
        except (TypeError, ValueError):
            return None

    def show_points():
        b = class_button("Points")
        if b is None:
            return False
        b.click()
        return sheet().property("natronGeoSpreadsheetClass") == "Points"

    def show_spreadsheet():
        if sheet_panel() is not None and sheet_panel().isVisible():
            return True
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("geometrySpreadsheet", split), "move the Geometry Spreadsheet panel beside the viewer")
        return False

    def points():
        """[(z, Cd r, Cd g, Cd b, mask or None)] per point, or None while the table is not ready."""
        z = column("P[z]")
        r, g, b = column("Cd[r]"), column("Cd[g]"), column("Cd[b]")
        if z is None or r is None or g is None or b is None or len(z) != GRID_POINTS:
            return None
        mask = column("mask")
        return [(z[i], r[i], g[i], b[i], mask[i] if mask is not None else None) for i in range(len(z))]

    # The drags start off the grid and a polygon mesh's points are never hit from beside it, so the
    # first dab lands inside the edge and the row's end points get the brush's soft edge (~0.97).
    def middle(rows):
        return [p for p in rows if abs(p[0]) < 0.01]

    def beyond(rows):
        return [p for p in rows if abs(p[0]) > RADIUS + 0.03]

    def is_red(p):
        return p[1] > 0.95 and p[2] < 0.05 and p[3] < 0.05

    def is_white(p):
        return p[1] > 0.999 and p[2] > 0.999 and p[3] > 0.999

    def painted_red():
        rows = points()
        return rows is not None and all(is_red(p) for p in middle(rows)) and all(is_white(p) for p in beyond(rows))

    def all_white():
        rows = points()
        return rows is not None and all(is_white(p) for p in rows)

    def cd_values():
        rows = points()
        return [p[1:4] for p in rows] if rows is not None else None

    def red_pixels(step=4):
        """Pixels of the view that are strongly red."""
        v = view()
        image = v.grab().toImage()
        if image.isNull():
            origin = v.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        count = 0
        for y in range(0, image.height(), step):
            for x in range(0, image.width(), step):
                c = image.pixelColor(x, y)
                if c.red() > 150 and c.green() < 60 and c.blue() < 60:
                    count += 1
        return count

    # Scene Graph

    def scene_graph():
        return found_panel("sceneGraph", "SceneGraphPanel")

    def tree():
        return child_of(scene_graph(), QTreeView, "sceneGraphTree")

    def inspector_path():
        w = child_of(scene_graph(), QWidget, "sceneGraphInspector")
        return str(w.property("natronSceneGraphInspectorPath") or "") if w is not None else ""

    def find_prim(path):
        m = tree().model()
        parent = QModelIndex()
        found = QModelIndex()
        for depth in range(1, path.count("/") + 1):
            prefix = "/" + "/".join(path.strip("/").split("/")[:depth])
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            found = QModelIndex()
            for r in range(m.rowCount(parent)):
                index = m.index(r, 0, parent)
                if str(index.data(Qt.UserRole + 1)) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def attribute_names():
        v = child_of(scene_graph(), QTreeView, "sceneGraphAttributes")
        m = v.model() if v is not None else None
        if m is None:
            return []
        return [str(m.index(r, 0).data()) for r in range(m.rowCount())]

    # Sections

    def paint_section():
        section("paint")
        v = view()
        centre = QPoint(v.width() // 2, v.height() // 2)
        hover(centre + QPoint(1, 0))
        hover(centre)
        ok = yield ("until", lambda: len(cursor()) == 4 and bool(cursor()[3]), POLL_TIMEOUT_S)
        check(ok, "hovering the grid draws the brush where it hits (cursor %r)" % (cursor(),))
        check(len(cursor()) == 4 and float(cursor()[2]) > 4., "the brush is drawn with its radius (%r)" % (cursor(),))
        hud = str(prop("natronGeoAttribPaintHud", ""))
        check("Paint FG" in hud and "Cd" in hud, "the HUD names the operation and the attribute (%r)" % hud)
        yield settle()
        shot("m429-cursor.png")

        start, end = across()
        drag(start, end)
        ok = yield ("until", painted_red, POLL_TIMEOUT_S)
        rows = points()
        report("NOTE Cd after the first stroke, middle row %r" % (middle(rows) if rows else None,))
        check(ok, "a left drag paints the middle row red and leaves points beyond the brush white")
        action = undo_action()
        check(action is not None and "Paint" in action.text(), "the stroke is an undo step (%r)" % (action.text() if action else None,))
        yield settle()
        shot("m429-painted.png")

        section("undo")
        require(action is not None and action.isEnabled(), "the Edit menu offers an enabled Undo")
        action.trigger()
        QApplication.processEvents()
        ok = yield ("until", all_white, POLL_TIMEOUT_S)
        check(ok, "one undo takes the whole stroke back to white")
        yield settle()
        shot("m429-undone.png")

        section("undo while painting")
        v.activateWindow()
        v.setFocus()
        half = QPoint((start.x() + end.x()) // 2, start.y())
        press(start)
        moves(start, half)
        QTest.keyClick(v, Qt.Key_Z, Qt.ControlModifier)
        QApplication.processEvents()
        moves(half, end)
        release(end)
        ok = yield ("until", painted_red, POLL_TIMEOUT_S)
        check(ok, "the stroke painted while Ctrl+Z was pressed lands whole")
        rows = points()
        check(rows is not None and len(rows) == GRID_POINTS, "Ctrl+Z with the pen down undid nothing (%d points)"
              % (len(rows) if rows else -1))

    def panel_children(cls):
        p = hold(panel_of(paint))
        try:
            return [hold(c) for c in p.findChildren(cls)] if p is not None else []
        except RuntimeError:
            return []

    def attributes_view():
        for t in panel_children(QTreeView):
            if t.metaObject().className().split("::")[-1] == "TableView":
                return hold(t)
        return None

    def show_page(title):
        for tabs in panel_children(QTabWidget):
            try:
                titles = [tabs.tabText(i) for i in range(tabs.count())]
                if title in titles:
                    tabs.setCurrentIndex(titles.index(title))
                    return True
            except RuntimeError:
                continue
        return False

    def table_section():
        section("attributes table")
        attributes = paint.getParam("attributes")
        attribute = paint.getParam("attribute")
        check(show_page("Attributes"), "the GeoAttribPaint panel has an Attributes page")
        yield settle()
        adds = [b for b in panel_children(QPushButton) if b.text() == "Add..."]
        require(len(adds) == 1, "the Attributes table has one Add... button (%d)" % len(adds))
        adds[0].click()
        QApplication.processEvents()
        added = "<type>color</type><name>Cd</name><type>color</type><name>attrib</name>"
        ok = yield ("until", lambda: attributes.getValue() == added, POLL_TIMEOUT_S)
        check(ok, "Add... appends a color row named attrib (%r)" % (attributes.getValue(),))
        ok = yield ("until", painted_red, POLL_TIMEOUT_S)
        check(ok, "adding a row leaves the paint on Cd")
        check(attribute.getValue() == 0, "Attribute stays on Cd after a row is added (%r)" % (attribute.getValue(),))

        view_ = attributes_view()
        require(view_ is not None, "the Attributes table is in the panel")
        index = view_.model().index(1, 0)
        check(view_.model().data(index) == "color", "the new row's type is color (%r)" % (view_.model().data(index),))
        view_.edit(index)
        QApplication.processEvents()
        combos = [hold(c) for c in view_.findChildren(QComboBox)]
        require(len(combos) == 1, "editing a type cell opens a menu (%d menus)" % len(combos))
        labels = [combos[0].itemText(i) for i in range(combos[0].count())]
        check(labels == ["Color", "Float", "Integer"], "the type menu lists Color, Float and Integer (%r)" % (labels,))
        yield settle()
        shot("m429-type-menu.png")
        combos[0].setCurrentIndex(1)
        combos[0].activated.emit(1)
        retyped = "<type>color</type><name>Cd</name><type>float</type><name>attrib</name>"
        ok = yield ("until", lambda: attributes.getValue() == retyped, POLL_TIMEOUT_S)
        check(ok, "picking Float stores float in the table (%r)" % (attributes.getValue(),))
        ok = yield ("until", painted_red, POLL_TIMEOUT_S)
        check(ok, "retyping the new row leaves the paint on Cd")
        yield settle()
        shot("m429-attributes-table.png")
        show_page("Main")

    def mask_section():
        section("mask")
        paint.getParam("attributes").setValue(TWO_ATTRIBUTES)
        attribute = paint.getParam("attribute")
        attribute.set("mask")
        ok = yield ("until", lambda: attribute.getValue() == 1, POLL_TIMEOUT_S)
        require(ok, "the attribute table's mask row can be chosen in Attribute (%r)" % (attribute.getValue(),))
        ok = yield ("until", lambda: points() is not None and all(p[4] == 0. for p in points()), POLL_TIMEOUT_S)
        check(ok, "the new float mask starts at 0 on every point")
        ok = yield ("until", lambda: "mask" in str(prop("natronGeoAttribPaintHud", "")), POLL_TIMEOUT_S)
        check(ok, "the HUD names mask (%r)" % (prop("natronGeoAttribPaintHud"),))
        yield settle()
        state["maskReds"] = red_pixels()
        report("NOTE red pixels while mask is shown: %d" % state["maskReds"])
        shot("m429-mask-grey.png")

        start, end = across()
        drag(start, end)
        ok = yield ("until", lambda: points() is not None and all(p[4] > 0.95 for p in middle(points())), POLL_TIMEOUT_S)
        check(ok, "a left drag paints mask to 1 on the middle row (%r)"
              % ([p[4] for p in middle(points() or [])],))
        before = [p[4] for p in points()] if points() else []
        yield settle()
        shot("m429-mask-painted.png")

        drag(start, end, Qt.ShiftModifier)
        ok = yield ("until", lambda: points() is not None and [p[4] for p in points()] != before, POLL_TIMEOUT_S)
        rows = points() or []
        report("NOTE mask after smoothing, middle row %r" % ([p[4] for p in middle(rows)],))
        check(ok and all(0. <= p[4] <= 1. for p in rows) and any(p[4] < 0.999 for p in middle(rows)),
              "a Shift drag smooths mask: the middle row falls below 1, every value stays in 0-1")
        yield settle()
        shot("m429-mask-smoothed.png")

        section("brush path")
        paint.getParam("showBrushPath").setValue(True)
        low_start, low_end = across(v_offset())
        press(low_start)
        moves(low_start, low_end)
        ok = yield ("until", lambda: int(prop("natronGeoAttribPaintPath", 0) or 0) > 1, POLL_TIMEOUT_S)
        check(ok, "Show Brush Path draws the open stroke (%r points)" % (prop("natronGeoAttribPaintPath"),))
        yield settle()
        shot("m429-brush-path.png")
        release(low_end)
        yield settle()
        check(int(prop("natronGeoAttribPaintPath", 0) or 0) == 0, "the path goes once the stroke ends")

        section("erase")
        drag(start, end, Qt.ControlModifier)
        ok = yield ("until", lambda: points() is not None and all(p[4] < 0.05 for p in middle(points())), POLL_TIMEOUT_S)
        check(ok, "a Ctrl drag erases mask back to 0 on the middle row (%r)"
              % ([p[4] for p in middle(points() or [])],))
        yield settle()
        shot("m429-mask-erased.png")

    def v_offset():
        return view().height() // 4

    def closed_section():
        section("panel closed")
        guitest.close_all_panels()
        ok = yield ("until", lambda: target() == "", POLL_TIMEOUT_S)
        check(ok, "with its panel closed the node is no longer painted (target %r)" % (target(),))
        yield settle()
        yield settle()
        reds = red_pixels()
        check(reds > state.get("maskReds", 0) + 20,
              "the view shows the real, red Cd (%d red pixels, %d while mask was shown)" % (reds, state.get("maskReds", 0)))
        shot("m429-panel-closed.png")

    def declining_auto_save(call):
        """Runs call() while a timer answers No to the modal question about a recent auto-save."""
        asked = []

        def answer():
            box = QApplication.activeModalWidget()
            if isinstance(box, QMessageBox) and "auto-save" in box.text():
                button = box.button(QMessageBox.StandardButton.No)
                if button is not None:
                    asked.append(box.text())
                    button.click()

        timer = QTimer()
        timer.timeout.connect(answer)
        timer.start(200)
        try:
            result = call()
        finally:
            timer.stop()
        return result, asked

    def reopen(path):
        require(app.saveProjectAs(path), "save the project to " + path)
        # A missing file would make the load raise a modal error and hang the run.
        require(os.path.isfile(path), "the saved project is at " + path)
        require(app.resetProject(), "reset the project (close it, keep the window)")
        _found.clear()
        yield ("sleep", SETTLE_MS)
        # An auto-save an edit started can outlive the reset; the load then asks, modally, whether
        # to use it. The saved project is the one under test.
        reopened, asked = declining_auto_save(lambda: app.loadProject(path))
        if asked:
            report("NOTE declined an auto-save of the closed project (%r)" % (asked[0],))
        require(reopened is not None, "reopen " + path)
        ok = yield ("until", lambda: app.getNode(paint_name) is not None, LOAD_TIMEOUT_S)
        require(ok, "the GeoAttribPaint is back after reopening")
        ok = yield ("until", lambda: view() is not None and scene_drawn(), LOAD_TIMEOUT_S)
        require(ok, "the view shows the reopened project")
        if not show_spreadsheet():
            yield ("until", lambda: sheet_panel() is not None and sheet_panel().isVisible(), POLL_TIMEOUT_S)
        yield ("until", show_points, POLL_TIMEOUT_S)

    def saved_section():
        section("save")
        expected = cd_values()
        require(expected is not None, "the painted Cd is read before saving")
        yield from reopen(os.path.join(work_dir, "m429-cache.ntpz"))
        check(bool(app.getNode(paint_name).getParam("bakedGeometry").getValue()),
              "with Save Point Cache to Project on, the project holds the point cache in bakedGeometry")
        ok = yield ("until", lambda: cd_values() == expected, POLL_TIMEOUT_S)
        check(ok, "reopened with the point cache saved, Cd matches")
        shot("m429-reopened.png")

        node = app.getNode(paint_name)
        node.getParam("savePointCacheToProject").setValue(False)
        yield ("sleep", SETTLE_MS)
        yield from reopen(os.path.join(work_dir, "m429-no-cache.ntpz"))
        check(not app.getNode(paint_name).getParam("bakedGeometry").getValue(),
              "with Save Point Cache to Project off, the project holds no point cache")
        ok = yield ("until", lambda: cd_values() == expected, POLL_TIMEOUT_S)
        check(ok, "reopened without the point cache, Cd still matches")
        shot("m429-reopened-no-cache.png")

    def usd_section():
        section("usd")
        node = app.getNode(to_usd_name)
        require(node is not None, "the GeoToUSD is there")
        viewer_node = app.getNode("Viewer1")
        viewer_node.disconnectInput(0)
        require(viewer_node.connectInput(0, node), "connect the Viewer to the GeoToUSD")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view shows the GeoToUSD scene")
        if scene_graph() is None or not scene_graph().isVisible():
            home = ancestor_of_class(view(), "TabWidget")
            require(home is not None, "the scene view is still in a pane")
            lower = app.getTabWidget(home.objectName()).splitVertically()
            require(lower is not None, "split the viewer's pane again")
            require(app.moveTab("sceneGraph", lower), "move the Scene Graph panel under the viewer")
            ok = yield ("until", lambda: scene_graph() is not None and scene_graph().isVisible(), POLL_TIMEOUT_S)
            require(ok, "the Scene Graph panel shows")
        tabs = child_of(scene_graph(), QTabWidget, "sceneGraphInspectorTabs")
        require(tabs is not None, "the Scene Graph inspector has its tabs")
        titles = [tabs.tabText(i) for i in range(tabs.count())]
        require("Attributes" in titles, "the inspector has an Attributes tab (%r)" % (titles,))
        tabs.setCurrentIndex(titles.index("Attributes"))
        ok = yield ("until", lambda: find_prim(MESH).isValid(), POLL_TIMEOUT_S)
        require(ok, "the Scene Graph lists " + MESH)
        selection = tree().selectionModel()
        index = find_prim(MESH)
        selection.select(index, QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        ok = yield ("until", lambda: inspector_path() == MESH and "primvars:mask" in attribute_names(), POLL_TIMEOUT_S)
        report("NOTE %s attributes %r" % (MESH, attribute_names()))
        check(ok, "the GeoToUSD mesh has primvars:mask")
        yield settle()
        shot("m429-usd-primvar.png")

    to_usd_name = to_usd.getScriptName()

    def steps():
        require(viewer.connectInput(0, paint), "connect the Viewer to the GeoAttribPaint")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

        if not show_spreadsheet():
            ok = yield ("until", lambda: sheet_panel() is not None and sheet_panel().isVisible(), POLL_TIMEOUT_S)
            require(ok, "the Geometry Spreadsheet panel shows")
        require(table() is not None and class_button("Points") is not None, "the spreadsheet has its table and class bar")
        ok = yield ("until", show_points, POLL_TIMEOUT_S)
        require(ok, "the spreadsheet shows the points")
        ok = yield ("until", all_white, POLL_TIMEOUT_S)
        require(ok, "the grid's points start white (%r)" % (headers(),))
        key(Qt.Key_A)
        yield settle()

        open_panel(paint)
        ok = yield ("until", lambda: panel_of(paint) is not None and target() == paint_name, POLL_TIMEOUT_S)
        require(ok, "with its settings panel open the view paints the GeoAttribPaint (target %r)" % (target(),))

        yield from paint_section()
        yield from table_section()
        yield from mask_section()
        yield from closed_section()
        yield from saved_section()
        yield from usd_section()

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
